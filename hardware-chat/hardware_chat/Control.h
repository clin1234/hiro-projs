#pragma once

String bootID;
uint32_t nextTicket = 1;
String lastProvider = "Not tested";

void snapshot(JsonDocument &d, JsonObjectConst q) {
    d["boot"] = bootID;
    d["ticket"] = nextTicket;
    d["id"] = turn.id;
    d["state"] = turn.state;
    d["activity"] = turn.activity;
    d["mine"] = turn.owner == q["client"].as<String>();
    d["duration"] = turn.elapsed;
    d["check"] = turn.diagnostic;
    d["manual"] = turn.manual;
    d["awaiting"] = awaiting;
    d["revision"] = config.revision;
    d["provider"] = config.url.length() ? lastProvider : "Not configured";
    d["saving"] = testingWiFi || restartAt != 0;
    d["notice"] = saveMessage;
    d["lan"] = lanIP;
    d["ap"] = apIP;
    d["host"] = hostName;
    d["v"] = hardwareVersion;
    if (q["received"] != turn.id || q["seenState"] != turn.state) {
        d["result"] = turn.result;
        d["question"] = turn.prompt;
    }
    if (q["v"] != hardwareVersion) {
        auto rows = d["pins"].to<JsonArray>();
        for (int i = 0; i < SignalCount; i++) {
            auto row = rows.add<JsonArray>();
            row.add(pins[i].name);
            row.add(pins[i].gpio);
            row.add(healthNames[pins[i].state]);
            row.add(pins[i].reason);
            if (i >= Lfl && ready(i)) {
                const Joint &j = joints[i - Lfl];
                row.add(j.low);
                row.add(j.neutral);
                row.add(j.high);
            }
        }
        d["walk"] = gaitCalibrated();
    }
}

String dispatch(JsonObjectConst q, JsonDocument &out) {
    String op = q["op"] | "";
    String client = q["client"] | "";
    String id = q["id"] | "";
    if (client.length() != 32 || q["boot"] != bootID) return "Reconnect to Cortex.";
    if (time(nullptr) < 1700000000 && q["time"].is<uint32_t>() && q["time"].as<uint32_t>() > 1700000000) {
        // A paired browser can supply UTC even on an isolated hotspot.
        timeval utc{time_t(q["time"].as<uint32_t>()), 0};
        settimeofday(&utc, nullptr);
    }
    if (turn.active && client == turn.owner && q["watch"] == turn.id) turn.lastSeen = millis();
    if (op == "poll") return "";
    if (op == "settings") {
        JsonDocument safe;
        config.describe(safe);
        out["settings"] = safe;
        return "";
    }
    if (op == "stop") {
        if (!id.length() || id != turn.id) return "This request has already ended.";
        turn.stop();
        return "";
    }
    if (op == "confirm") {
        if (id != turn.id || !turn.diagnostic || turn.stopping || awaiting < 0 || client != turn.owner)
            return "No pending check for this browser.";
        return diagnose(q);
    }
    if (id.length() && id == turn.id) return "";
    if (turn.active || testingWiFi || restartAt) return "Cortex is busy.";
    if (op == "save") {
        uint32_t prior = config.revision;
        String error = updateSettings(q);
        if (prior != config.revision && q["group"] == "provider") {
            clearConversation();
            lastProvider = "Not tested";
        }
        return error;
    }
    if (op == "clear") {
        clearConversation();
        turn.prompt = turn.result = turn.id = "";
        turn.state = "idle";
        return "";
    }
    if (id.length() != 32 || q["ticket"] != nextTicket) return "Outdated request. Refresh the board state.";
    if (op == "chat") {
        String prompt = q["text"] | "";
        prompt.trim();
        if (!config.url.length()) return "Set up a model in Settings first.";
        if (!prompt.length() || prompt.length() > 1536) return "Enter up to 1,536 bytes.";
        ++nextTicket;
        turn.begin(id, client, false);
        beginChat(prompt);
        return "";
    }
    if (op != "check" && op != "manual") return "Unknown command";
    ++nextTicket;
    turn.begin(id, client, true);
    modelIO.clock.pause();
    motionError = "";
    if (op == "check") {
        turn.diagnostic = true;
        turn.activity = "Checking hardware";
        String error = diagnose(q);
        if (error.length()) turn.finish("error", error);
    } else {
        String result = operate(q["name"] | "", q["args"].as<JsonObjectConst>());
        if (motion == Still) toolDone(result);
        else turn.activity = result;
    }
    return "";
}

// Authenticated, replay-resistant packets on both Wi-Fi and Nordic UART.
// Each direction uses a fresh random IV, with the session and sequence as AAD.
struct PanelSession {
    String id;
    uint32_t seq = 0;
    uint32_t used = 0;
};
PanelSession sessions[6];
uint8_t appKey[16];

String hex(const uint8_t *bytes, size_t n) {
    const char digit[] = "0123456789abcdef";
    String s;
    if (!s.reserve(2 * n)) return "";
    for (size_t i = 0; i < n; ++i) {
        s += digit[bytes[i] >> 4];
        s += digit[bytes[i] & 15];
    }
    return s;
}

bool unhex(const char *s, size_t n, uint8_t *buf) {
    for (size_t i = 0; i < n; ++i) {
        int value = 0;
        for (int j = 0; j < 2; ++j) {
            char c = *s++;
            if (!isxdigit(c)) return false;
            value = value * 16 + (c <= '9' ? c - '0' : tolower(c) - 'a' + 10);
        }
        buf[i] = value;
    }
    return true;
}

String randomID() {
    uint32_t id[4];
    for (auto &i : id) i = rp2040.hwrand32();
    return hex((uint8_t *)id, sizeof(id));
}

bool cryptPacket(bool encrypt, const String &aad, uint8_t *packet, size_t n) {
    br_aes_ct_ctr_keys aes;
    br_aes_ct_ctr_init(&aes, appKey, sizeof(appKey));
    br_gcm_context gcm;
    br_gcm_init(&gcm, &aes.vtable, br_ghash_ctmul32);
    br_gcm_reset(&gcm, packet, 12);
    br_gcm_aad_inject(&gcm, aad.c_str(), aad.length());
    br_gcm_flip(&gcm);
    br_gcm_run(&gcm, encrypt, packet + 12, n);
    if (!encrypt) return br_gcm_check_tag(&gcm, packet + 12 + n);
    br_gcm_get_tag(&gcm, packet + 12 + n);
    return true;
}

String handlePacket(const String &wire) {
    if (wire == "CORTEX/1") {
        auto *slot = &sessions[0];
        for (auto &s : sessions) {
            if (!s.id.length()) { slot = &s; break; }
            if (millis() - s.used > millis() - slot->used) slot = &s;
        }
        slot->id = randomID();
        slot->used = millis();
        slot->seq = 0;
        return "CORTEX/1 " + bootID + " " + slot->id;
    }
    int split = wire.indexOf('.', 33);
    if (split < 34 || split > 43 || wire[32] != '.' || wire.length() > 6700) return "invalid";
    String prefix = wire.substring(0, split);
    String sid = wire.substring(0, 32);
    uint32_t seq = wire.substring(33, split).toInt();
    PanelSession *current = nullptr;
    for (auto &s : sessions) if (s.id == sid && millis() - s.used < 300000) current = &s;
    if (!current || seq <= current->seq) return "expired";
    size_t size = wire.length() - split - 1;
    if (size < 58 || size % 2) return "invalid";
    size_t n = size / 2 - 28;
    std::unique_ptr<uint8_t[]> data(new (std::nothrow) uint8_t[n + 28]);
    if (!data || !unhex(wire.c_str() + split + 1, n + 28, data.get()) ||
        !cryptPacket(false, prefix + ".request", data.get(), n)) return "unauthorized";
    current->seq = seq;
    current->used = millis();
    JsonDocument q, d;
    if (deserializeJson(q, data.get() + 12, n) || !q.is<JsonObject>()) return "invalid";
    String error = dispatch(q.as<JsonObjectConst>(), d);
    if (error.length()) d["error"] = error;
    snapshot(d, q.as<JsonObjectConst>());
    if (turn.state == "stopped") d["event"] = "STOPPED";
    n = measureJson(d);
    if (n > 16384 || d.overflowed()) return "overflow";
    data.reset(new (std::nothrow) uint8_t[n + 28]);
    if (!data) return "overflow";
    for (int i = 0; i < 12; i += 4) {
        uint32_t value = rp2040.hwrand32();
        memcpy(data.get() + i, &value, 4);
    }
    serializeJson(d, data.get() + 12, n + 1);
    cryptPacket(true, prefix + ".reply", data.get(), n);
    return prefix + "." + hex(data.get(), n + 28);
}
