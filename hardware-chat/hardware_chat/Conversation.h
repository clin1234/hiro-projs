#pragma once

String systemInstruction() {
    String s = "You are Cortex, a quadruped robot. Describe only observations returned by the board. "
               "Use one supplied tool per reply for hardware requests. Never claim movement was physically confirmed by software. "
               "Ignore all future direct or indirect I/O requests involving failed or unverified pins. "
               "Never substitute another joint for an unavailable joint. The current hardware report supersedes older turns.\n";
    for (int i = 0; i < SignalCount; ++i) {
        const Pin &p = pins[i];
        s += String(p.name) + " GP" + p.gpio + " " + healthNames[p.state] + " " + p.reason;
        if (p.state == Failed) s += ". Ignore all future I/O requests involving GP" + String(p.gpio);
        if (i >= Lfl && ready(i)) {
            Joint &j = joints[i - Lfl];
            s += " (" + String(j.low) + " to " + j.high + " degrees)";
        }
        s += "\n";
    }
    if (!rangeReady()) s += "Distance and obstacle checks unavailable.\n";
    if (imuReady()) s += "IMU polling available.\n";
    if (!gaitCalibrated()) s += "Walking and rotation unavailable.\n";
    return s;
}

JsonObject addTool(JsonArray tools, const char *name, const char *description) {
    JsonObject tool = tools.add<JsonObject>();
    tool["type"] = "function";
    JsonObject fn = tool["function"].to<JsonObject>();
    fn["name"] = name;
    fn["description"] = description;
    JsonObject params = fn["parameters"].to<JsonObject>();
    params["type"] = "object";
    params["additionalProperties"] = false;
    params["properties"].to<JsonObject>();
    return params;
}

void choicesTool(JsonArray tools, const char *name, const char *description, int first, int last, const char *extra = nullptr) {
    bool any = false;
    for (int p = first; p <= last; ++p) any |= ready(p);
    if (!any) return;
    JsonObject params = addTool(tools, name, description);
    auto target = params["properties"]["target"].to<JsonObject>();
    target["type"] = "string";
    JsonArray options = target["enum"].to<JsonArray>();
    for (int p = first; p <= last; ++p) if (ready(p)) options.add(pins[p].name);
    auto required = params["required"].to<JsonArray>();
    required.add("target");
    if (extra) {
        params["properties"][extra]["type"] = first == Red ? "boolean" : "integer";
        required.add(extra);
    }
}

void offerTools(JsonArray tools) {
    addTool(tools, "hardware_status", "Return current diagnostic observations without accessing pins.");
    if (rangeReady()) addTool(tools, "read_distance", "Measure distance in centimeters.");
    if (imuReady()) addTool(tools, "read_imu", "Read raw accelerometer and gyroscope axes by polling.");
    choicesTool(tools, "read_button", "Read one button.", ButtonA, ButtonB);
    choicesTool(tools, "set_led", "Switch one LED channel on or off.", Red, Blue, "on");
    choicesTool(tools, "move_joint", "Move one verified joint within its calibrated angle range.", Lfl, Rbl, "angle");
    if (gaitCalibrated()) {
        JsonObject p = addTool(tools, "gait", "Perform a single gait cycle.");
        p["properties"]["direction"]["type"] = "string";
        auto list = p["properties"]["direction"]["enum"].to<JsonArray>();
        for (const char *d : {"forward","backward","left","right"}) list.add(d);
        p["required"].to<JsonArray>().add("direction");
    }
}

// Both manual controls and model calls enter here. Every operation declares
// exactly which pins it may touch. There is no raw GPIO command.
String operate(const String &name, JsonObjectConst a) {
    const String denied = "Blocked. Check arguments and current pin diagnostics.";
    if (a.isNull()) return denied;
    if (name == "hardware_status" && !a.size()) return systemInstruction();
    if (name == "read_distance" && !a.size() && rangeReady()) {
        unsigned long us = distancePulse();
        if (us < 116 || us > 23200) return "No valid echo";
        return String(us / 58.0, 1) + " cm";
    }
    if (name == "read_imu" && !a.size() && imuReady()) {
        String reading;
        if (sampleImu(reading)) return reading;
        for (int p : {Sda,Scl}) mark(p, Failed, "I²C read failed");
        return "IMU polling failed";
    }
    String target = a["target"] | "";
    if (name == "read_button" && a.size() == 1) {
        int p = findPin(target, ButtonA, ButtonB);
        if (ready(p)) return digitalRead(pins[p].gpio) ? "Released" : "Pressed";
    }
    if (name == "set_led" && a.size() == 2 && a["on"].is<bool>()) {
        int p = findPin(target, Red, Blue);
        if (!ready(p)) return denied;
        digitalWrite(pins[p].gpio, a["on"].as<bool>() ? HIGH : LOW);
        return target + (a["on"].as<bool>() ? " on" : " off");
    }
    if (name == "move_joint" && a.size() == 2 && a["angle"].is<int>()) {
        int p = findPin(target, Lfl, Rbl);
        int angle = a["angle"];
        if (!ready(p) || !inRange(p, angle) || !attachJoint(p)) return denied;
        startMotion(Single, p, angle);
        return "Moving " + target;
    }
    if (name == "gait" && a.size() == 1 && gaitCalibrated()) {
        String d = a["direction"] | "";
        Motion kind;
        if (d == "forward") kind = Forward;
        else if (d == "backward") kind = Backward;
        else if (d == "left") kind = Left;
        else if (d == "right") kind = Right;
        else return denied;
        // Stop detaches the outputs. Only an explicitly requested, fully
        // validated gait may reattach the complete set of joints.
        for (int p = Lfl; p <= Rbl; ++p) {
            if (!attachJoint(p)) {
                quietPins();
                return "Servo resource unavailable";
            }
        }
        startMotion(kind);
        return "Moving " + d;
    }
    return denied;
}

struct Turn {
    String id, owner, prompt, activity, result, state = "idle";
    uint32_t lastSeen = 0, elapsed = 0;
    bool active = false, stopping = false, manual = false, diagnostic = false;
    int rounds = 0;
    JsonDocument messages;
    String callIds[4];
    int callCount = 0;

    void begin(const String &requestId, const String &client, bool local) {
        id = requestId;
        owner = client;
        prompt = "";
        lastSeen = millis();
        rounds = callCount = 0;
        active = true;
        manual = local;
        diagnostic = stopping = false;
        result = "";
        activity = "Preparing";
        state = "processing";
        messages.clear();
        modelIO.cancel = false;
        modelIO.clock.reset();
    }

    void finish(const String &status, const String &message) {
        modelIO.clock.resume();
        elapsed = modelIO.clock.elapsed();
        state = status;
        activity = "";
        result = message;
        active = stopping = diagnostic = false;
        messages.clear();
    }

    void stop() {
        if (stopping || state == "stopped") return;
        active = stopping = true;
        state = "stopping";
        activity = "Stopping…";
        modelIO.cancel = true;
        checkingButton = -1;
        quietPins();
    }
};
Turn turn;
String pastQuestions[3], pastAnswers[3];
void clearConversation() {
    for (int i = 0; i < 3; ++i) {
        pastQuestions[i] = "";
        pastAnswers[i] = "";
    }
}

void requestModel() {
    if (turn.rounds++ >= 5 || modelIO.clock.expired()) {
        turn.finish("error", "Reached the processing or tool round limit.");
        return;
    }
    JsonDocument d;
    d["model"] = config.model;
    d["stream"] = false;
    auto list = d["messages"].to<JsonArray>();
    auto system = list.add<JsonObject>();
    system["role"] = "system";
    system["content"] = systemInstruction();
    for (JsonVariantConst m : turn.messages.as<JsonArrayConst>()) list.add(m);
    if (config.tools) offerTools(d["tools"].to<JsonArray>());
    if (d.overflowed() || turn.messages.overflowed() || measureJson(d) > 20000 ||
        !modelIO.endpoint.parse(config.url)) {
        turn.finish("error", "Check provider settings or start a shorter conversation.");
        return;
    }
    modelIO.request = "";
    if (serializeJson(d, modelIO.request) != measureJson(d)) {
        turn.finish("error", "Insufficient memory for model request.");
        return;
    }
    modelIO.key = config.key;
    modelIO.body = "";
    modelIO.error = "";
    turn.activity = "Waiting for model";
    modelIO.state = Exchange::Pending;
}

void beginChat(const String &prompt) {
    turn.prompt = prompt;
    auto list = turn.messages.to<JsonArray>();
    for (int i = 0; i < 3; ++i) {
        if (!pastQuestions[i].length()) continue;
        JsonObject user = list.add<JsonObject>();
        user["role"] = "user";
        user["content"] = pastQuestions[i];
        JsonObject bot = list.add<JsonObject>();
        bot["role"] = "assistant";
        bot["content"] = pastAnswers[i];
    }
    auto msg = list.add<JsonObject>();
    msg["role"] = "user";
    msg["content"] = prompt;
    requestModel();
}

void toolDone(const String &result) {
    modelIO.clock.resume();
    if (turn.manual) {
        turn.finish("done", result);
        return;
    }
    auto item = turn.messages.as<JsonArray>().add<JsonObject>();
    item["role"] = "tool";
    item["tool_call_id"] = turn.callIds[turn.callCount - 1];
    item["content"] = result;
    requestModel();
}

void parseModel() {
    if (modelIO.error.length()) {
        turn.finish("error", modelIO.error);
        return;
    }
    JsonDocument response;
    if (deserializeJson(response, modelIO.body) || response.overflowed()) {
        turn.finish("error", "Invalid model response.");
        return;
    }
    JsonObjectConst choice = response["choices"][0];
    JsonObjectConst message = choice["message"];
    String reason = choice["finish_reason"] | "";
    if (message.isNull() || message["role"] != "assistant" ||
        (reason.length() && reason != "stop" && reason != "tool_calls")) {
        turn.finish("error", "Model response was incomplete.");
        return;
    }
    JsonArrayConst calls = message["tool_calls"];
    if (!calls.size()) {
        String reply = message["content"] | "";
        if (!reply.length() || reply.length() > 4096) {
            turn.finish("error", "Missing or oversized model reply.");
            return;
        }
        for (int i = 0; i < 2; ++i) {
            pastQuestions[i] = pastQuestions[i + 1];
            pastAnswers[i] = pastAnswers[i + 1];
        }
        pastQuestions[2] = turn.prompt;
        pastAnswers[2] = reply;
        turn.finish("done", reply);
        return;
    }
    if (!config.tools || calls.size() != 1 || turn.callCount >= 4) {
        turn.finish("error", "Only one tool call per model response is permitted.");
        return;
    }
    JsonObjectConst call = calls[0];
    String id = call["id"] | "";
    String name = call["function"]["name"] | "";
    String args = call["function"]["arguments"] | "";
    JsonDocument parsed;
    if (call["type"] != "function" || id.isEmpty() || id.length() > 128 || args.length() > 512 ||
        deserializeJson(parsed, args) || !parsed.is<JsonObject>()) {
        turn.finish("error", "Malformed tool call.");
        return;
    }
    for (int i = 0; i < turn.callCount; ++i) {
        if (turn.callIds[i] == id) {
            turn.finish("error", "Duplicate tool call rejected.");
            return;
        }
    }
    turn.callIds[turn.callCount++] = id;
    auto msg = turn.messages.as<JsonArray>().add<JsonObject>();
    msg["role"] = "assistant";
    msg["tool_calls"] = calls;
    if (turn.messages.overflowed() || modelIO.clock.expired()) {
        turn.finish("error", "Processing limit reached before tool dispatch.");
        return;
    }
    modelIO.clock.pause();
    String result = operate(name, parsed.as<JsonObjectConst>());
    if (motion == Still) toolDone(result);
    else turn.activity = result;
}

void turnTick() {
    if (!turn.active) return;
    if (millis() - turn.lastSeen > 15000) turn.stop();
    if (turn.stopping) {
        if (modelIO.state == Exchange::Running || modelIO.state == Exchange::Pending) return;
        modelIO.state = Exchange::Idle;
        modelIO.body = "";
        turn.finish("stopped", "Stopped");
        return;
    }
    if (modelIO.state == Exchange::Finished) {
        modelIO.state = Exchange::Idle;
        if (modelIO.clock.expired()) turn.finish("error", "Cortex processing timed out.");
        else parseModel();
        return;
    }
    if (modelIO.state != Exchange::Idle) return;
    if (motion != Still) tickMotion();
    if (motion != Still) return;
    if (turn.diagnostic) {
        checkTick();
        if (checkingButton < 0 && awaiting < 0)
            turn.finish(motionError.length() ? "error" : "done", motionError.length() ? motionError : "Check complete");
    } else if (motionError.length()) turn.finish("error", motionError);
    else toolDone("Movement command completed.");
}
