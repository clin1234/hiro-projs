#pragma once
#include "device.h"

struct Endpoint {
    String host, path;
    uint16_t port = 0;
    bool secure = false;

    bool parse(const String &url) {
        secure = url.startsWith("https://");
        if (!secure && !url.startsWith("http://")) return false;
        if (url.length() > 400 || url.indexOf('#') >= 0 || url.indexOf('?') >= 0) return false;
        for (char c : url) if (c <= ' ' || c == '\\') return false;
        int start = secure ? 8 : 7;
        int end = url.indexOf('/', start);
        host = end < 0 ? url.substring(start) : url.substring(start, end);
        path = end < 0 ? "" : url.substring(end);
        if (path == "" || path == "/") path = "/v1/chat/completions";
        if (path == "/v1" || path == "/v1/") path = "/v1/chat/completions";
        int colon = host.indexOf(':');
        port = secure ? 443 : 80;
        if (colon >= 0) {
            String digits = host.substring(colon + 1);
            if (digits.length() > 5 || !digits.length()) return false;
            for (char c : digits) if (!isdigit(c)) return false;
            if (digits.toInt() < 1 || digits.toInt() > 65535) return false;
            port = digits.toInt();
            host.remove(colon);
        }
        for (char c : host) if (!isalnum(c) && c != '.' && c != '-') return false;
        return host.length() && host.length() <= 253;
    }
};

struct Settings {
    String ssid, password, apName = setupSSID, apPassword = setupPassword;
    String url, key, model, mode = "both";
    bool tools = true;
    uint32_t revision = 0;

    void describe(JsonDocument &d, bool disk = false) const {
        d["revision"] = revision;
        d["ssid"] = ssid;
        d["apName"] = apName;
        d["url"] = url;
        d["model"] = model;
        d["mode"] = mode;
        d["tools"] = tools;
        if (disk) {
            d["schema"] = 1;
            d["password"] = password;
            d["apPassword"] = apPassword;
            d["key"] = key;
        } else {
            d["hasKey"] = key.length() != 0;
            d["hasPassword"] = password.length() != 0;
            d["hasApPassword"] = apPassword.length() != 0;
        }
    }

    bool valid() const {
        Endpoint ep;
        if (mode != "both" && mode != "station" && mode != "ap") return false;
        if (apName.isEmpty() || apName.length() > 32 || ssid.length() > 32) return false;
        if (apPassword.length() < 8 || apPassword.length() > 63) return false;
        if (password.length() && (password.length() < 8 || password.length() > 63)) return false;
        for (char c : key) if (c <= ' ' || c > '~') return false;
        if (key.length() > 512 || model.length() > 128) return false;
        if (!url.length()) return !model.length() && !key.length();
        return ep.parse(url) && model.length() && (ep.secure || !key.length());
    }
};

Settings config;
bool diskReady = false;
String saveMessage;
extern "C" uint8_t _FS_start, _FS_end;

void loadSettings() {
    // Initialize a completely erased partition once. Never format on a mount error.
    LittleFS.setConfig(LittleFSConfig(false));
    diskReady = LittleFS.begin();
    if (!diskReady && uintptr_t(&_FS_end) > uintptr_t(&_FS_start)) {
        for (uintptr_t p = uintptr_t(&_FS_start); p < uintptr_t(&_FS_end); ++p) {
            if (*reinterpret_cast<const uint8_t *>(p) != 0xff) {
                saveMessage = "Storage error. Settings are read-only.";
                return;
            }
        }
        diskReady = LittleFS.format() && LittleFS.begin();
    }
    if (!diskReady) {
        saveMessage = "Select a flash layout with LittleFS.";
        return;
    }
    if (!LittleFS.exists("/settings")) return;
    File f = LittleFS.open("/settings", "r");
    JsonDocument d;
    if (!f || f.size() > 4096 || deserializeJson(d, f) || d["schema"] != 1) {
        saveMessage = "Settings unreadable. Using the setup hotspot.";
        return;
    }
    Settings saved;
    saved.ssid = d["ssid"].as<String>();
    saved.password = d["password"].as<String>();
    saved.apName = d["apName"].as<String>();
    saved.apPassword = d["apPassword"].as<String>();
    saved.mode = d["mode"].as<String>();
    saved.model = d["model"].as<String>();
    saved.url = d["url"].as<String>();
    saved.key = d["key"].as<String>();
    saved.tools = d["tools"];
    saved.revision = d["revision"];
    if (saved.valid()) config = saved;
    else saveMessage = "Invalid settings. Using the setup hotspot.";
}

bool commitSettings(Settings next) {
    JsonDocument d, before;
    next.describe(d, true);
    config.describe(before, true);
    if (!diskReady || d.overflowed() || before.overflowed()) return false;
    if (d == before) return true;
    next.revision++;
    d["revision"] = next.revision;
    File f = LittleFS.open("/candidate", "w");
    if (!f) return false;
    size_t count = serializeJson(d, f);
    f.close();
    File check = LittleFS.open("/candidate", "r");
    JsonDocument copy;
    if (!check || count != measureJson(d) || check.size() != count ||
        deserializeJson(copy, check) || copy != d) return false;
    check.close();
    if (!LittleFS.rename("/candidate", "/settings")) return false;
    config = next;
    saveMessage = "Saved on Cortex";
    return true;
}

bool stationUp() {
    return WiFi.getMode() != WIFI_AP && WiFi.getMode() != WIFI_OFF &&
           WiFi.connected() && WiFi.localIP().isSet();
}

bool hotspotUp = false;
String apIP, lanIP;
bool startingStation = false;
uint32_t lastRetry = 0;
Settings candidate;
bool testingWiFi = false;
uint32_t testStart = 0;
uint32_t restartAt = 0;

void startStation(const Settings &s) {
    WiFi.mode(WIFI_AP_STA);
    WiFi.setHostname(hostName);
    WiFi.beginNoBlock(s.ssid.c_str(), s.password.length() ? s.password.c_str() : nullptr);
    lastRetry = millis();
}

void startHotspot() {
    IPAddress ip(192, 168, 42, 1);
    if (stationUp() && !((uint32_t(WiFi.localIP()) ^ uint32_t(ip)) & uint32_t(WiFi.subnetMask()))) ip[2] = 43;
    WiFi.mode(stationUp() ? WIFI_AP_STA : WIFI_AP);
    WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0));
    hotspotUp = WiFi.beginAP(config.apName.c_str(), config.apPassword.c_str()) == WL_CONNECTED;
    apIP = hotspotUp ? WiFi.softAPIP().toString() : "";
    Serial.println(hotspotUp ? "Cortex hotspot: https://" + apIP : "Hotspot failed");
}

void startNetwork() {
    WiFi.setTimeout(3500);
    if (config.ssid.length() && config.mode != "ap") {
        startStation(config);
        startingStation = true;
    } else {
        startHotspot();
    }
}

String updateSettings(JsonObjectConst p) {
    if (!diskReady) return "Storage unavailable";
    if (p["revision"] != config.revision) return "Settings changed. Reopen Settings.";
    Settings next = config;
    String group = p["group"] | "";
    if (group == "provider") {
        String url = p["url"] | "";
        if (url != config.url && config.key.length() && !p["key"].is<String>())
            return "Enter a key for the new endpoint or select Clear.";
        if (p["key"].is<String>()) next.key = p["key"].as<String>();
        next.url = url;
        next.model = p["model"] | "";
        next.tools = p["tools"] | true;
        if (!next.model.length() || !next.url.length()) return "Enter an endpoint and a model.";
        if (url.startsWith("http://") && next.key.length()) return "Use HTTPS with an API key.";
    } else if (group == "station") {
        next.ssid = p["ssid"] | "";
        if (next.ssid.isEmpty()) return "Enter a network name.";
        if (next.ssid != config.ssid && !p["password"].is<String>())
            return "Enter the network password or select Open network.";
        if (p["password"].is<String>()) next.password = p["password"].as<String>();
        if (next.mode == "ap") next.mode = "both";
    } else if (group == "hotspot") {
        next.apName = p["apName"] | "";
        if (next.apName != config.apName && !p["apPassword"].is<String>())
            return "Enter a password for the renamed hotspot.";
        if (p["apPassword"].is<String>()) next.apPassword = p["apPassword"].as<String>();
        next.mode = p["mode"] | "both";
        if (next.mode == "station" && !next.ssid.length()) return "Set up existing Wi-Fi first.";
    } else return "Unknown settings group";
    if (!next.valid()) return "Check the URL, model, network names and password lengths.";
    if (group == "station" && (next.ssid != config.ssid || next.password != config.password || !stationUp())) {
        candidate = next;
        startingStation = false;
        testingWiFi = true;
        testStart = millis();
        saveMessage = "Testing Wi-Fi…";
        startStation(candidate);
        return "";
    }
    uint32_t prior = config.revision;
    if (!commitSettings(next)) return "Could not verify the saved settings.";
    if (group == "hotspot" && prior != config.revision) restartAt = millis() + 2500;
    saveMessage = "Saved on Cortex";
    return "";
}

void networkTick(bool idle) {
    uint32_t now = millis();
    if (restartAt && int32_t(now - restartAt) >= 0) rp2040.reboot();
    if (startingStation && (stationUp() || now - lastRetry > 11000)) {
        startingStation = false;
        if (!stationUp() || config.mode != "station") startHotspot();
    }
    if (testingWiFi && now - testStart >= 500 && (stationUp() || now - testStart > 16000)) {
        testingWiFi = false;
        if (!stationUp() || !commitSettings(candidate)) {
            saveMessage = "Wi-Fi test or save failed. Previous settings restored.";
            WiFi.disconnect();
            if (config.ssid.length() && config.mode != "ap") startStation(config);
            if (!hotspotUp && !stationUp()) startHotspot();
        } else {
            saveMessage = "Saved on Cortex";
            // Restart to restore the requested interface mode and check subnet overlap.
            restartAt = now + 2500;
        }
        candidate = Settings();
    }
    String address = stationUp() ? WiFi.localIP().toString() : "";
    if (address != lanIP) {
        lanIP = address;
        if (address.length()) {
            Serial.println("Cortex LAN: " + address + " / https://" + hostName + ".local");
            MDNS.begin(hostName);
            MDNS.addService("https", "tcp", 443);
        }
    }
    if (lanIP.length()) MDNS.update();
    if (idle && !startingStation && !testingWiFi && !restartAt && !stationUp() && config.mode != "ap" &&
        config.ssid.length() && now - lastRetry > 45000) {
        if (!hotspotUp) startHotspot();
        startStation(config);
    }
}
