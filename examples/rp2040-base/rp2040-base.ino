// Waveshare RP2040-Zero, Arduino-Pico (Earle Philhower), L298N.
// Send V 0.10 0.0 + LF at 20-50 Hz. STOP or 250 ms silence disables EN.
// T ms ticksL ticksR speedL speedR pwmL pwmR fault  (mm/s, unsigned ticks).
// Remove ENA/ENB jumpers. External 10k pull-down on each EN. Common GND.
#include <Arduino.h>
#include <hardware/watchdog.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// Luckfox UART TX -> GP1, RX <- GP0, common GND. No autonomous start.
// (bench build: Luckfox UART4, GPIO1_C5 TX / GPIO1_C4 RX; see docs/robot.md)
#define LINK Serial1
constexpr int MOTOR_LED=14;

// 68 mm wheels, 135 mm track, one 20-slot disc per wheel (1:1).
constexpr float DIAMETER_M = 0.068f;
constexpr float TRACK_M = 0.135f;
constexpr int PULSES_REV = 20; // rising edges per wheel revolution, including gearing
constexpr float STEP_M = 3.14159265f * DIAMETER_M / PULSES_REV;
constexpr float MAX_SPEED = 0.30f; // per wheel, m/s
constexpr float ACCEL = 0.60f; // m/s^2
constexpr int PWM_MIN = 110, PWM_LIMIT = 255; // tune with wheels lifted
constexpr float FF = 310, KP = 100, KI = 140; // PWM units, SI speeds
constexpr bool INVERT_LEFT = false, INVERT_RIGHT = false;
static_assert(PULSES_REV > 0 && DIAMETER_M > 0 && TRACK_M > 0, "Invalid geometry");

struct Wheel {
  const int enc, en, a, b;
  const bool invert;
  volatile uint32_t ticks = 0, edge = 0, period = 0;
  float target = 0, ramp = 0, speed = 0, integral = 0;
  int pwm = 0, lastSign = 0;
  uint32_t offAt = 0, started = 0, baseline = 0;
  Wheel(int e,int p,int x,int y,bool inv): enc(e),en(p),a(x),b(y),invert(inv) {}
  void begin(void (*isr)()) {
    pinMode(en,OUTPUT); digitalWrite(en,LOW);
    pinMode(a,OUTPUT); pinMode(b,OUTPUT);
    pinMode(enc,INPUT); // external pull-up to 3.3 V
    attachInterrupt(digitalPinToInterrupt(enc),isr,RISING);
  }
  void pulse() {
    uint32_t now = micros(), delta = now-edge;
    if (delta < 120) return; // reject short glitches
    period = delta; edge = now; ticks++;
  }
  void idle() {
    if (pwm) { analogWrite(en,0); offAt = millis(); }
    pwm = 0; integral = 0; ramp = 0;
  }
  bool update(float dt, uint32_t now) {
    noInterrupts();
    uint32_t n = ticks, t = edge, p = period;
    interrupts();
    uint32_t age = micros()-t;
    // One sensor per wheel measures magnitude only. Use edge period at low speed.
    float measured = 0;
    if (p && age < 600000 && n-baseline >= 2 && pwm)
      measured = STEP_M*1e6f / (age > p ? age : p);
    speed += dt/(0.055f+dt)*(measured-speed);
    if (target == 0) { idle(); speed = 0; return true; }
    int sign = target > 0 ? 1 : -1;
    if (sign != lastSign && lastSign) {
      if (pwm) { idle(); return true; }
      if (now-offAt < 120) return true;
    }
    if (!pwm) {
      started = now; baseline = n; speed = 0; lastSign = sign;
      bool forward = (sign > 0) != invert;
      digitalWrite(a,forward); digitalWrite(b,!forward);
    } else {
      // Latch fault if either encoder stops producing pulses.
      uint32_t limit = (uint32_t)fminf(3000, fmaxf(800, 3000*STEP_M/fabsf(target)));
      if (now-started > limit && (n == baseline || age > limit*1000u)) return false;
    }
    ramp += constrain(fabsf(target)-ramp,-ACCEL*dt,ACCEL*dt);
    float error = ramp-speed;
    float u = PWM_MIN + FF*ramp + KP*error + integral;
    bool kick = n == baseline && now-started < 150;
    if (!kick && (u < PWM_LIMIT || error < 0) && (u > 1 || error > 0))
      integral = constrain(integral+KI*error*dt,-60.f,60.f);
    int duty = constrain((int)lroundf(u),1,PWM_LIMIT);
    if (kick) duty=PWM_LIMIT;
    analogWrite(en,duty); pwm = sign*duty;
    return true;
  }
};

// Wheel(encoder, enable PWM, IN1 or IN3, IN2 or IN4, invert)
Wheel leftWheel(2,3,4,5,INVERT_LEFT), rightWheel(9,8,7,6,INVERT_RIGHT);
void leftISR() { leftWheel.pulse(); }
void rightISR() { rightWheel.pulse(); }

bool fault = false, active = false;
uint32_t lastCommand, lastControl, lastReport;
void haltBase() {
  digitalWrite(MOTOR_LED,LOW);
  active = false;
  leftWheel.target = rightWheel.target = 0;
  leftWheel.idle(); rightWheel.idle();
}
void command(char *line) {
  if (!strcmp(line,"STOP")) { haltBase(); fault = false; return; }
  if (fault || strncmp(line,"V ",2)) { haltBase(); return; }
  char *middle, *end;
  float v = strtof(line+2,&middle);
  if (middle == line+2 || *middle != ' ') { haltBase(); return; }
  float w = strtof(middle+1,&end);
  if (end == middle+1 || *end || !isfinite(v) || !isfinite(w) ||
      fabsf(v)>1 || fabsf(w)>8) { haltBase(); return; }
  float l = v-w*TRACK_M/2, r = v+w*TRACK_M/2;
  float scale = MAX_SPEED/fmaxf(MAX_SPEED,fmaxf(fabsf(l),fabsf(r)));
  if (fabsf(l*scale)<0.015f) l=0;
  if (fabsf(r*scale)<0.015f) r=0;
  if (!l && !r) { haltBase(); return; }
  leftWheel.target = l*scale; rightWheel.target = r*scale;
  lastCommand = millis(); active = true;
}
void receiveCommands() {
  static char line[48];
  static unsigned len = 0;
  static bool bad = false;
  static uint32_t stamp;
  if (len && millis()-stamp > 100) bad = true;
  for (int i=0; i<96 && LINK.available(); ++i) {
    int c = LINK.read(); stamp = millis();
    if (c == '\n') {
      if (len && line[len-1]=='\r') --len;
      line[len]=0;
      if (!bad) command(line); else haltBase();
      len=0; bad=false;
    } else if (len >= sizeof(line)-1 || (c!='\r' && (c<32 || c>126))) {
      bad=true; haltBase();
    } else line[len++]=(char)c;
  }
}
void setup() {
  pinMode(MOTOR_LED,OUTPUT); digitalWrite(MOTOR_LED,LOW);
  analogWriteFreq(1000); analogWriteRange(255);
  leftWheel.begin(leftISR); rightWheel.begin(rightISR);
  Serial1.setTX(0); Serial1.setRX(1); Serial1.begin(115200);
  lastControl = micros();
  watchdog_enable(500,true);
}
void loop() {
  receiveCommands();
  uint32_t now = millis(), us = micros(), elapsed = us-lastControl;
  if (active && (now-lastCommand >= 250 || elapsed > 100000)) haltBase();
  if (elapsed >= 10000) {
    lastControl = us;
    float dt = elapsed*1e-6f;
    if (!leftWheel.update(dt,now) || !rightWheel.update(dt,now)) {
      fault = true; haltBase();
    }
  }
  digitalWrite(MOTOR_LED,(leftWheel.pwm || rightWheel.pwm)?HIGH:LOW);
  if (now-lastReport >= 50) {
    lastReport = now;
    char buf[96];
    int size = snprintf(buf,sizeof(buf),"T %lu %lu %lu %d %d %d %d %d\n",
      (unsigned long)now,(unsigned long)leftWheel.ticks,(unsigned long)rightWheel.ticks,
      (int)lroundf(leftWheel.speed*1000),(int)lroundf(rightWheel.speed*1000),
      leftWheel.pwm,rightWheel.pwm,(int)fault);
    if (size>0 && size<(int)sizeof(buf) && LINK.availableForWrite()>=1)
      LINK.write((const uint8_t*)buf,size);
  }
  watchdog_update();
}
