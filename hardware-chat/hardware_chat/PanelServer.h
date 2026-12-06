#pragma once

// BLE and HTTP handlers never execute hardware concurrently. The HTTPS task
// passes one complete frame to the controller, which owns all mutable state.
BLEServiceUART uart(1024, 20);
String webInput, webOutput;
std::atomic<bool> webRequest{false};
String bleInput, bleOutput;
bool discardFrame = false;
size_t sentBytes = 0;
uint32_t sentAt = 0;

void controlTick() {
    if (webRequest.load()) {
        webOutput = handlePacket(webInput);
        webRequest = false;
    }
    if (uart.overflow()) discardFrame = true;
    for (int count = 0; count < 256 && uart.available(); count++) {
        int c = uart.read();
        if (c == '\r' || c < 0) continue;
        if (c == '\n') {
            bleOutput = discardFrame ? "invalid" : handlePacket(bleInput);
            bleOutput += '\n';
            sentBytes = 0;
            discardFrame = false;
            bleInput = "";
        } else if (bleInput.length() >= 6700) discardFrame = true;
        else if (!discardFrame) bleInput += char(c);
    }
    if (sentBytes < bleOutput.length() && millis() - sentAt >= 12) {
        size_t n = std::min(size_t(20), bleOutput.length() - sentBytes);
        uart.write((const uint8_t *)bleOutput.c_str() + sentBytes, n);
        uart.flush();
        sentBytes += n;
        sentAt = millis();
        if (sentBytes == bleOutput.length()) bleOutput = "";
    }
}

bool readLine(Client &c, String &s, uint32_t start) {
    s = "";
    while (millis() - start < 2500 && s.length() < 1024) {
        if (!c.available()) {
            if (!c.connected()) return false;
            delay(2);
            continue;
        }
        int b = c.read();
        if (b == '\n') return true;
        if (b >= 0 && b != '\r') s += char(b);
    }
    return false;
}

void servePanel(Client &c) {
    uint32_t start = millis();
    String line;
    if (!readLine(c, line, start)) return;
    bool page = line.startsWith("GET / ");
    bool api = line.startsWith("POST /rpc ");
    int len = 0;
    size_t total = 0;
    do {
        if (!readLine(c, line, start)) return;
        total += line.length();
        if (total > 8192) return;
        line.toLowerCase();
        if (line.startsWith("content-length:")) len = line.substring(15).toInt();
    } while (line.length());
    if (page) {
        c.printf("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Encoding: gzip\r\n"
                 "Cache-Control: no-store\r\nX-Frame-Options: DENY\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                 unsigned(sizeof(panel)));
        for (size_t n = 0; n < sizeof(panel);) {
            size_t written = c.write(panel + n, std::min(size_t(1024), sizeof(panel) - n));
            if (!written) return;
            n += written;
        }
        return;
    }
    if (!api || len < 1 || len > 6700) {
        c.print("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return;
    }
    webInput = "";
    if (!webInput.reserve(len)) return;
    while (webInput.length() < size_t(len)) {
        if (millis() - start > 4500) return;
        if (!c.available()) { delay(2); continue; }
        int ch = c.read();
        if (ch < 0) return;
        webInput += char(ch);
    }
    webRequest = true;
    while (webRequest.load()) delay(1);
    c.printf("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nCache-Control: no-store\r\n"
             "Content-Length: %u\r\nConnection: close\r\n\r\n", unsigned(webOutput.length()));
    c.print(webOutput);
}

void panelTask(void *) {
    BearSSL::X509List certificate(serverCert);
    BearSSL::PrivateKey privateKey(serverKey);
    BearSSL::ServerSessions cache(4);
    BearSSL::WiFiServerSecure https(443);
    https.setECCert(&certificate, BR_KEYTYPE_EC, &privateKey);
    https.setCache(&cache);
    https.begin();
    WiFiServer redirect(80);
    redirect.begin();
    for (;;) {
        auto plain = redirect.accept();
        if (plain) {
            auto ip = plain.localIP();
            String dest = ip == WiFi.softAPIP() ? ip.toString() : String(hostName) + ".local";
            plain.print("HTTP/1.1 302 Found\r\nLocation: https://" + dest + "/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            plain.stop();
        }
        auto secure = https.accept();
        if (secure) {
            secure.setTimeout(1200);
            servePanel(secure);
            secure.stop();
        }
        delay(3);
    }
}
