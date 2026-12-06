#pragma once

enum Signal { Red, Green, Blue, ButtonA, ButtonB, Trig, Echo, Scl, Sda, Ad0, Interrupt, Lfl, Lfs, Lbs, Lbl, Rfl, Rfs, Rbs, Rbl, SignalCount };
enum Health { Unverified, Ready, Failed };
struct Pin {
    const char *name;
    uint8_t gpio;
    Health state = Unverified;
    String reason = "Awaiting check";
};

Pin pins[SignalCount] = {
    {"Red",7}, {"Green",6}, {"Blue",8}, {"Button A",1}, {"Button B",0},
    {"Trig",9}, {"Echo",22}, {"SCL",17}, {"SDA",16}, {"AD0",15}, {"INT",14},
    {"LFL",18}, {"LFS",19}, {"LBS",20}, {"LBL",21},
    {"RFL",13}, {"RFS",12}, {"RBS",11}, {"RBL",10}
};
const char *healthNames[] = {"unverified", "ready", "failed"};
uint32_t hardwareVersion = 1;
HIRO robot;
struct Joint {
    Servo *servo;
    int low = 0, neutral = 0, high = 0;
    int last = 0;
};
Joint joints[] = {{&robot.lfl}, {&robot.lfs}, {&robot.lbs}, {&robot.lbl},
                  {&robot.rfl}, {&robot.rfs}, {&robot.rbs}, {&robot.rbl}};
bool busStarted = false;
volatile bool dataReady = false;
bool switchingAD0 = false;
uint8_t imuAddr = 0x68;
int awaiting = -1;
uint32_t confirmStart;
void onDataReady() { dataReady = true; }

void mark(int index, Health state, const String &detail) {
    pins[index].state = state;
    pins[index].reason = detail;
    ++hardwareVersion;
}

bool ready(int i) { return i >= 0 && i < SignalCount && pins[i].state == Ready; }
bool imuReady() { return ready(Scl) && ready(Sda) && (!switchingAD0 || ready(Ad0)); }
bool rangeReady() { return ready(Trig) && ready(Echo); }

int findPin(const String &name, int first, int last) {
    for (int i = first; i <= last; ++i) if (name == pins[i].name) return i;
    return -1;
}

void startBus() {
    if (busStarted) return;
    Wire.setSDA(pins[Sda].gpio);
    Wire.setSCL(pins[Scl].gpio);
    Wire.begin();
    Wire.setTimeout(15, true);
    busStarted = true;
}

bool readRegisters(uint8_t address, uint8_t reg, uint8_t *data, int count) {
    Wire.beginTransmission(address);
    Wire.write(reg);
    if (Wire.endTransmission(false) || Wire.requestFrom(address, (size_t)count) != count) return false;
    for (int i = 0; i < count; i++) data[i] = Wire.read();
    return true;
}

bool writeRegister(uint8_t reg, uint8_t value) {
    Wire.beginTransmission(imuAddr);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

bool hasImu(uint8_t address) {
    uint8_t id = 0;
    return readRegisters(address, 0x75, &id, 1) && id == 0x68;
}

bool sampleImu(String &result) {
    uint8_t bytes[14];
    startBus();
    if (!readRegisters(imuAddr, 0x3b, bytes, sizeof(bytes))) return false;
    result = "Raw acceleration XYZ and gyro XYZ:";
    for (int i = 0; i < 14; i += 2) {
        if (i != 6) result += " " + String(int16_t(bytes[i] << 8 | bytes[i + 1]));
    }
    return true;
}

void checkImu(bool driveAddress) {
    startBus();
    const auto address = pins[Ad0].gpio;
    switchingAD0 = driveAddress;
    if (driveAddress) {
        pinMode(address, OUTPUT);
        digitalWrite(address, LOW);
        delay(2);
        bool low = hasImu(0x68) && !hasImu(0x69);
        digitalWrite(address, HIGH);
        delay(2);
        bool high = hasImu(0x69) && !hasImu(0x68);
        digitalWrite(address, LOW);
        delay(2);
        mark(Ad0, low && high ? Ready : Failed, low && high ? "Address followed GP15" : "Address did not follow GP15");
    } else {
        pinMode(address, INPUT);
        mark(Ad0, Unverified, "Passive address. Confirm wiring before switching.");
    }
    imuAddr = hasImu(0x68) ? 0x68 : 0x69;
    String sample;
    bool ok = hasImu(imuAddr) && writeRegister(0x6b, 0);
    if (ok) {
        delay(35);
        ok = sampleImu(sample);
    }
    for (int i : {Scl, Sda}) mark(i, ok ? Ready : Failed, ok ? "WHO_AM_I and sample passed" : "No valid MPU-6050 sample");
    if (!ok) {
        mark(Interrupt, Unverified, "Requires working I²C");
        return;
    }
    pinMode(pins[Interrupt].gpio, INPUT);
    dataReady = false;
    attachInterrupt(digitalPinToInterrupt(pins[Interrupt].gpio), onDataReady, RISING);
    bool enabled = writeRegister(0x38, 1);
    uint32_t start = millis();
    while (enabled && !dataReady && millis() - start < 90) delay(1);
    detachInterrupt(digitalPinToInterrupt(pins[Interrupt].gpio));
    writeRegister(0x38, 0);
    mark(Interrupt, enabled && dataReady ? Ready : Failed, enabled && dataReady ? "Data-ready edge" : "No data-ready edge. Polling available.");
}

unsigned long distancePulse() {
    digitalWrite(pins[Trig].gpio, HIGH);
    delayMicroseconds(10);
    digitalWrite(pins[Trig].gpio, LOW);
    return pulseIn(pins[Echo].gpio, HIGH, 26000UL);
}

void checkRange(bool knownTarget) {
    unsigned long us = 0;
    for (int trial = 0; trial < 3; ++trial) {
        if (trial) delay(60);
        us = distancePulse();
        if (us >= 116 && us <= 23200) break;
    }
    bool ok = us >= 116 && us <= 23200;
    String message = ok ? String(us / 58.0, 1) + " cm" : (knownTarget ? "Known-target echo test failed" : "No valid echo. Try a known target.");
    for (int i : {Trig, Echo}) mark(i, ok ? Ready : knownTarget ? Failed : Unverified, message);
}

void setupPins() {
    for (int i : {Red, Green, Blue, Trig}) {
        digitalWrite(pins[i].gpio, LOW);
        pinMode(pins[i].gpio, OUTPUT);
    }
    pinMode(pins[Echo].gpio, INPUT);
    for (int i : {ButtonA, ButtonB}) {
        pinMode(pins[i].gpio, INPUT_PULLUP);
        mark(i, Unverified, digitalRead(pins[i].gpio) ? "Idle high. Check press and release." : "Low at boot. Check for stuck input.");
    }
    for (int i = Red; i <= Blue; i++) {
        digitalWrite(pins[i].gpio, HIGH);
        delay(140);
        digitalWrite(pins[i].gpio, LOW);
        mark(i, Unverified, "Output initialized. Confirm color.");
    }
    for (int i = Lfl; i <= Rbl; i++) {
        pinMode(pins[i].gpio, INPUT);
        mark(i, Unverified, "Idle. Support robot and calibrate.");
    }
    checkRange(false);
    checkImu(false);
}

bool inRange(int pin, int angle) {
    const Joint &joint = joints[pin - Lfl];
    return angle >= joint.low && angle <= joint.high;
}

bool attachJoint(int pin) {
    Joint &j = joints[pin - Lfl];
    if (!j.servo->attached()) {
        j.servo->attach(pins[pin].gpio, angleToPulse(j.low), angleToPulse(j.high), j.last);
    }
    if (j.servo->attached()) return true;
    mark(pin, Failed, "Servo pulse resource unavailable");
    return false;
}

bool gaitCalibrated() {
    for (int p = Lfl; p <= Rbl; ++p) {
        // Stance 55, step 18 and stride 10. Include every target of each phase.
        if (!ready(p)) return false;
        if (p == Lfl || p == Lbl) {
            if (!inRange(p,108) || !inRange(p,125)) return false;
        } else if (p == Rfl || p == Rbl) {
            if (!inRange(p,55) || !inRange(p,72)) return false;
        } else if (!inRange(p,80) || !inRange(p,100)) return false;
    }
    return true;
}

bool canWalk() {
    if (!gaitCalibrated()) return false;
    for (auto &j : joints) if (!j.servo->attached()) return false;
    return true;
}

enum Motion { Still, Single, Forward, Backward, Left, Right, Calibration };
Motion motion = Still;
MotionNode phase(0), subphase(0);
uint32_t motionStart, lastStep;
int movingPin, targetAngle;
bool returning;
String motionError;

void endMotion() {
    motion = Still;
    phase.setStep(0);
    subphase.setStep(0);
}

void startMotion(Motion kind, int pin = -1, int angle = 0) {
    endMotion();
    phase.setNextNode(&subphase);
    motionError = "";
    movingPin = pin;
    targetAngle = angle;
    motionStart = millis();
    returning = false;
    motion = kind;
}

void quietPins() {
    endMotion();
    awaiting = -1;
    for (auto &j : joints) {
        if (j.servo->attached()) {
            j.last = j.servo->readMicroseconds();
            j.servo->detach();
        }
    }
    for (int p : {Red,Green,Blue,Trig}) {
        if (pins[p].state != Failed) digitalWrite(pins[p].gpio, LOW);
    }
    if (busStarted) Wire.end();
    busStarted = false;
    ++hardwareVersion;
}

void tickMotion() {
    uint32_t now = millis();
    if (motion == Still || now - lastStep < 15) return;
    lastStep = now;
    if (now - motionStart > 12000) {
        motionError = "Motion timed out";
        quietPins();
        return;
    }
    if (motion == Calibration || motion == Single) {
        Joint &j = joints[movingPin - Lfl];
        if ((motion == Single && !ready(movingPin)) || !inRange(movingPin, targetAngle) || !j.servo->attached()) {
            motionError = "Joint unavailable";
            quietPins();
            return;
        }
        if (!rtMove(*j.servo, targetAngle, 12)) return;
        if (motion == Calibration && !returning) {
            returning = true;
            targetAngle = j.neutral;
            return;
        }
        if (motion == Calibration) {
            awaiting = movingPin;
            confirmStart = now;
            ++hardwareVersion;
        }
        endMotion();
        return;
    }
    if (!canWalk()) {
        motionError = "Gait requires eight verified, calibrated joints";
        quietPins();
        return;
    }
    int prior = phase.getStep();
    switch (motion) {
        case Forward: walkForwardRT(robot,55,18,10,12,0,&phase); break;
        case Backward: walkBackwardRT(robot,55,18,10,12,0,&phase); break;
        case Left: rotateCounterClockwiseRT(robot,55,18,10,12,&phase); break;
        case Right: rotateClockwiseRT(robot,55,18,10,12,&phase); break;
        default: break;
    }
    if (prior == 1 && phase.getStep() == 0) endMotion();
}

int checkingButton = -1;
bool pressed, lastLevel, observedIdle;
uint32_t changedAt, buttonStart;

void checkTick() {
    uint32_t now = millis();
    if (checkingButton >= 0) {
        bool level = digitalRead(pins[checkingButton].gpio);
        if (level != lastLevel) {
            lastLevel = level;
            changedAt = now;
        }
        if (now - changedAt >= 30) {
            if (level) observedIdle = true;
            if (!level && observedIdle) pressed = true;
            if (level && pressed) {
                mark(checkingButton, Ready, "Debounced press and release");
                checkingButton = -1;
            }
        }
        if (checkingButton >= 0 && now - buttonStart > 12000) {
            mark(checkingButton, !level ? Failed : Unverified, !level ? "Stuck low" : "No press observed");
            checkingButton = -1;
        }
    }
    if (awaiting >= 0 && now - confirmStart > 15000) {
        if (awaiting <= Blue) digitalWrite(pins[awaiting].gpio, LOW);
        else joints[awaiting - Lfl].servo->detach();
        mark(awaiting, Unverified, "Confirmation timed out");
        awaiting = -1;
    }
}

String diagnose(JsonObjectConst q) {
    int p = q["pin"] | -1;
    if (p < 0 || p >= SignalCount) return "Unknown signal";
    if (awaiting >= 0) {
        if (p != awaiting || !q["pass"].is<bool>()) return "Complete the current check first";
        bool pass = q["pass"];
        if (p <= Blue) digitalWrite(pins[p].gpio, LOW);
        else if (!pass) joints[p - Lfl].servo->detach();
        mark(p, pass ? Ready : Failed, pass ? "Confirmed by operator" : "Operator reported failure");
        awaiting = -1;
        return "";
    }
    if (q["pass"].is<bool>()) return "Check expired";
    if (p <= Blue) {
        mark(p, Unverified, "Confirm the illuminated color");
        digitalWrite(pins[p].gpio, HIGH);
        awaiting = p;
        confirmStart = millis();
    } else if (p <= ButtonB) {
        mark(p, Unverified, "Press and release within 12 seconds");
        checkingButton = p;
        pressed = false;
        lastLevel = digitalRead(pins[p].gpio);
        observedIdle = lastLevel;
        changedAt = buttonStart = millis();
    } else if (p <= Echo) checkRange(true);
    else if (p <= Interrupt) checkImu(q["drive"] == true);
    else {
        int lo = q["min"] | -1, mid = q["neutral"] | -1, hi = q["max"] | -1;
        if (q["supported"] != true || lo < 0 || hi > 180 || mid < lo + 3 || mid > hi - 3)
            return "Support the robot and supply calibrated angles with 3° clearance.";
        Joint &j = joints[p - Lfl];
        if (j.servo->attached()) j.servo->detach();
        j.low = lo;
        j.neutral = mid;
        j.high = hi;
        j.last = angleToPulse(mid);
        mark(p, Unverified, "Checking joint");
        if (!attachJoint(p)) return "Servo resource unavailable";
        startMotion(Calibration, p, mid + 3);
    }
    return "";
}
