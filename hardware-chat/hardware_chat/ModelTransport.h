#pragma once

// BearSSL asks for just the signing root. Decoding every system root at once
// would leave too little heap for the inbound HTTPS session and Bluetooth.
class FlashRoots : public BearSSL::CertStoreBase {
    BearSSL::X509List *anchor = nullptr;
    static const br_x509_trust_anchor *find(void *ctx, void *dn, size_t len) {
        auto &store = *static_cast<FlashRoots *>(ctx);
        for (const Root &r : roots) {
            if (len != sizeof(r.hash) || memcmp(r.hash, dn, len)) continue;
            store.anchor = new (std::nothrow) BearSSL::X509List(r.der, r.size);
            if (!store.anchor || !store.anchor->getCount()) return nullptr;
            auto *ta = const_cast<br_x509_trust_anchor *>(store.anchor->getTrustAnchors());
            if (ta->dn.len < len) return nullptr;
            memcpy(ta->dn.data, dn, len);
            ta->dn.len = len;
            return ta;
        }
        return nullptr;
    }
    static void release(void *ctx, const br_x509_trust_anchor *) {
        auto &store = *static_cast<FlashRoots *>(ctx);
        delete store.anchor;
        store.anchor = nullptr;
    }
public:
    ~FlashRoots() { delete anchor; }
    void installCertStore(br_x509_minimal_context *ctx) override {
        br_x509_minimal_set_dynamic(ctx, this, find, release);
    }
};

// Only the controller owns the clock between requests. Ownership transfers
// to the HTTP task with Pending and back to the controller with Finished.
struct TurnClock {
    uint32_t started, excluded, pausedAt;
    bool paused;
    void reset() {
        started = millis();
        excluded = 0;
        paused = false;
    }
    void pause() {
        if (!paused) pausedAt = millis();
        paused = true;
    }
    void resume() {
        if (paused) excluded += millis() - pausedAt;
        paused = false;
    }
    uint32_t elapsed() const {
        return (paused ? pausedAt : millis()) - started - excluded;
    }
    bool expired() const { return elapsed() >= 29500; } // reserve time for cleanup
};

struct Exchange {
    enum State { Idle, Pending, Running, Finished };
    std::atomic<State> state{Idle};
    std::atomic<bool> cancel{false};
    TurnClock clock;
    String request, body, error;
    Endpoint endpoint;
    String key;
    uint32_t receivedAt, responseStart;
    static constexpr size_t limit = 12288;

    bool interrupted() {
        if (cancel.load()) return true;
        if (clock.expired()) error = "Cortex processing timed out.";
        return error.length() > 0;
    }

    // Read directly from the transport after ArduinoHttpClient sends the POST.
    // Its blocking responseBody/status helpers cannot service cancellation.
    int nextByte(Client &socket) {
        while (!interrupted()) {
            if (millis() - receivedAt > 60000 || millis() - responseStart > 120000) {
                error = "Model response timed out.";
                break;
            }
            if (socket.available()) {
                clock.resume();
                int b = socket.read();
                if (b >= 0) {
                    receivedAt = millis();
                    return b;
                }
            }
            if (!socket.connected()) break;
            clock.pause();
            delay(3);
        }
        clock.resume();
        return -1;
    }

    bool line(Client &socket, String &s) {
        s = "";
        while (s.length() < 1024) {
            int c = nextByte(socket);
            if (c < 0) return false;
            if (c == '\n') return true;
            if (c != '\r') s += char(c);
        }
        return false;
    }

    bool readResponse(Client &socket) {
        responseStart = receivedAt = millis();
        String s;
        if (!line(socket, s) || !s.startsWith("HTTP/1.")) return false;
        int status = s.substring(9, 12).toInt();
        if (status < 200 || status >= 300) {
            error = "Model endpoint returned HTTP " + String(status) + ".";
            return false;
        }
        bool chunked = false;
        long length = -1;
        size_t headers = 0;
        for (;;) {
            if (!line(socket, s)) return false;
            if (!s.length()) break;
            headers += s.length();
            if (headers > 8192) return false;
            s.toLowerCase();
            if (s.startsWith("content-length:")) length = s.substring(15).toInt();
            if (s.startsWith("transfer-encoding:") && s.indexOf("chunked") >= 0) chunked = true;
        }
        if (length > (long)limit || !body.reserve(length > 0 ? length : limit)) return false;
        do {
            if (chunked) {
                if (!line(socket, s)) return false;
                char *end = nullptr;
                length = strtol(s.c_str(), &end, 16);
                if (end == s.c_str() || (*end && *end != ';') || length < 0) return false;
                if (!length) return true;
            }
            if (length > long(limit - body.length())) return false;
            for (long i = 0; length < 0 || i < length; ++i) {
                int ch = nextByte(socket);
                if (ch < 0) return length < 0 && !interrupted();
                if (!ch || body.length() == limit || !body.concat(char(ch))) return false;
            }
            if (chunked && (!line(socket, s) || s.length())) return false;
        } while (chunked);
        return true;
    }

    void exchange(Client &socket) {
        socket.setTimeout(1000);
        HttpClient http(socket, endpoint.host.c_str(), endpoint.port);
        http.beginRequest();
        if (http.post(endpoint.path.c_str()) != 0) {
            error = "Cannot connect to the model endpoint. Check its address and TLS settings.";
        } else if (!interrupted()) {
            http.sendHeader("Content-Type", "application/json");
            http.sendHeader("Content-Length", (int)request.length());
            if (key.length()) http.sendHeader("Authorization", ("Bearer " + key).c_str());
            http.beginBody();
            size_t sent = 0;
            while (sent < request.length() && !interrupted()) {
                size_t n = http.write((const uint8_t *)request.c_str() + sent, std::min(size_t(512), request.length() - sent));
                if (!n) { error = "Request transmission failed."; break; }
                sent += n;
            }
            http.endRequest();
            if (!interrupted() && !readResponse(socket) && !interrupted())
                error = "Incomplete or oversized model response.";
        }
        http.stop();
        clock.resume();
    }

    void run() {
        if (endpoint.secure) {
            if (time(nullptr) < 1700000000) {
                error = "Clock unavailable for certificate validation.";
                return;
            }
            FlashRoots certificates;
            BearSSL::WiFiClientSecure socket;
            socket.setCertStore(&certificates);
            socket.setTLSConnectTimeout(6000);
            exchange(socket);
        } else {
            WiFiClient socket;
            exchange(socket);
        }
    }
};
Exchange modelIO;

void modelTask(void *) {
    for (;;) {
        if (modelIO.state == Exchange::Pending) {
            modelIO.state = Exchange::Running;
            if (!modelIO.cancel) modelIO.run();
            modelIO.key = "";
            modelIO.request = "";
            modelIO.state = Exchange::Finished;
        }
        delay(3);
    }
}
