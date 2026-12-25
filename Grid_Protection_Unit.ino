/*
  ============================================================================
   GRID PROTECTION UNIT  -  Arduino Mega 2560 firmware
   Electronics I project
  ============================================================================

   WHAT THIS PROGRAM DOES
   ----------------------
   The hardware circuit (Zener + Q1/Q2 latch + MOSFET) trips the breaker on
   OVER-VOLTAGE all by itself, even with this Arduino unplugged.

   This program adds the "smart" layer on top:
     1. Measures the bus voltage (A0) and the temperature (DHT11 on D3).
     2. Trips the breaker on OVER-TEMPERATURE by driving D8 HIGH.
     3. Reads D9 (STATUS) to know if the breaker is closed or open.
     4. Shows everything on the 16x2 LCD and on the LEDs and buzzer.
     5. Sends the readings to the Serial Monitor / Serial Plotter so you can
        record test results for the report.
     6. SWITCH-ONTO-FAULT (SOTF) BLOCK: if S1 resets the hardware latch while
        the bus voltage is STILL too high, this program immediately holds the
        breaker open (D8 HIGH) until the voltage comes back down. Without it,
        the motor would run for the trip delay (~2 s) and then trip again.
        Real protective relays have the same feature, called "SOTF".

   PIN MAP (matches the wiring diagram)
   ------------------------------------
     A0  <- bus voltage through the divide-by-4 network (R1-R4)
     D3  <- DHT11 temperature/humidity module, data pin (digital, one wire)
     D2  <- S2 "MCU reset / acknowledge" button to GND (uses internal pull-up)
     D4  -> red    FAULT LED
     D5  -> yellow TEMP WARN LED
     D6  -> green  GRID OK LED
     D7  -> buzzer driver (Q4)
     D8  -> MCU trip output (Q3): HIGH opens the breaker
     D9  <- STATUS: HIGH = breaker closed, LOW = breaker open
     D22 -> LCD RS     D23 -> LCD E
     D24 -> LCD D4     D25 -> LCD D5     D26 -> LCD D6     D27 -> LCD D7
     (LCD RW, VSS and K to GND; VDD to 5V; A to 5V through 220 ohm;
      V0 to the contrast pot.  This is the kit's LCD1602 in 4-bit mode.)

   LIBRARY NEEDED
   --------------
   LiquidCrystal.h comes built into the Arduino IDE.
   For the DHT11: Tools -> Manage Libraries -> search "DHT sensor library"
   -> install the one by Adafruit, and click "Install all" when it asks to
   add "Adafruit Unified Sensor" too.

   BOARD SETTINGS
   --------------
   Tools -> Board -> Arduino AVR Boards -> "Arduino Mega or Mega 2560"
   Tools -> Processor -> "ATmega2560 (Mega 2560)"
  ============================================================================
*/

#include <LiquidCrystal.h>
#include <DHT.h>

// ---------------------------------------------------------------------------
// 1. PIN NUMBERS
//    "const" means the value can never change while the program runs.
//    Giving pins names makes the code readable: PIN_TRIP instead of 8.
// ---------------------------------------------------------------------------
const uint8_t PIN_VBUS      = A0;
const uint8_t PIN_DHT       = 3;     // DHT11 data pin
const uint8_t PIN_ACK_BTN   = 2;
const uint8_t PIN_LED_FAULT = 4;
const uint8_t PIN_LED_WARN  = 5;
const uint8_t PIN_LED_OK    = 6;
const uint8_t PIN_BUZZER    = 7;
const uint8_t PIN_TRIP      = 8;
const uint8_t PIN_STATUS    = 9;

// ---------------------------------------------------------------------------
// 2. CALIBRATION AND LIMITS  (change these to match your bench measurements)
// ---------------------------------------------------------------------------
const float VREF          = 5.00;   // measure the Mega's 5V pin with a DMM and type it here
const float BUS_DIVIDER   = 4.00;   // (R1+R2+R3+R4) / R4 = 40k / 10k
const float OV_TRIP_V     = 13.5;   // hardware trip point (for the display only;
                                    // the real trip point is set by RV1)
const float TEMP_WARN_C   = 35.0;   // yellow LED on
const float TEMP_TRIP_C   = 40.0;   // MCU opens the breaker
const float TEMP_CLEAR_C  = 33.0;   // must cool below this before a reset is allowed
                                    // (the gap 33-40 is called HYSTERESIS)

// SWITCH-ONTO-FAULT limits. These are the voltages the LCD SHOWS (the A0
// reading), which is about 1 V lower than the bench supply because of D1 and
// the divider.  To tune: set the supply to your hardware trip voltage, read the
// "Bus:" value on the LCD, and set SOTF_BLOCK_V about 0.3-0.5 V BELOW it.
const float SOTF_BLOCK_V  = 12.8;   // reset with the bus at or above this = BLOCKED
const float SOTF_CLEAR_V  = 12.3;   // bus must drop below this before reclosing
                                    // (another hysteresis gap: 12.3-12.8)

const unsigned long SAMPLE_PERIOD_MS = 100;   // how often we measure (10 times a second)
const unsigned long SERIAL_PERIOD_MS = 500;   // how often we print to the Serial Monitor
const unsigned long BEEP_PERIOD_MS   = 400;   // buzzer on/off time while alarming

// DHT11 temperature sensor object. It is a DIGITAL sensor: it sends its
// reading as a string of bits on one wire, and the library decodes them.
DHT dht(PIN_DHT, DHT11);
const unsigned long DHT_PERIOD_MS = 2000;   // the DHT11 can only be read about once a second
const uint8_t DHT_MAX_FAILS = 5;            // 5 bad reads in a row (~10 s) = sensor error

// Kit LCD1602 wired in 4-bit mode (only data lines D4-D7 are used).
// The order of the numbers is: RS, E, D4, D5, D6, D7.
const uint8_t LCD_RS = 22, LCD_E = 23, LCD_D4 = 24, LCD_D5 = 25, LCD_D6 = 26, LCD_D7 = 27;
LiquidCrystal lcd(LCD_RS, LCD_E, LCD_D4, LCD_D5, LCD_D6, LCD_D7);

// ---------------------------------------------------------------------------
// 3. THE STATE MACHINE
//    An "enum" is a list of named values. The unit is always in exactly ONE
//    of these states, and the rules below decide when it moves between them.
// ---------------------------------------------------------------------------
enum GridState {
  STATE_GRID_OK,      // breaker closed, everything normal
  STATE_HW_TRIP,      // hardware opened the breaker (over-voltage, latched)
  STATE_TEMP_TRIP,    // this program opened the breaker (over-temperature)
  STATE_SOTF_BLOCK    // S1 was reset while the over-voltage was still there,
                      // so this program is holding the breaker open
};

GridState state = STATE_GRID_OK;

// Global variables: shared by all the functions below.
float busVolts    = 0.0;
float tempC       = 0.0;
float humidity    = 0.0;
bool  tempSensorOK = false;      // false until the first good DHT11 reading
uint8_t dhtFails   = 0;
unsigned long lastDhtMs = 0;
bool  breakerClosed = true;
bool  alarmSilenced = false;      // S2 pressed during a fault -> buzzer quiet
float peakBusVolts  = 0.0;        // highest voltage seen in the last fault

bool  ackEvent = false;          // set when S2 is pressed, cleared once used

unsigned long lastSampleMs = 0;
unsigned long lastSerialMs = 0;

// ---------------------------------------------------------------------------
// 4. HELPER FUNCTIONS
// ---------------------------------------------------------------------------

// Read an analog pin 16 times and return the average.
// Averaging removes noise so the LCD numbers do not flicker.
int readAveraged(uint8_t pin) {
  long sum = 0;                         // "long" holds bigger numbers than "int"
  for (int i = 0; i < 16; i++) {
    sum += analogRead(pin);             // analogRead gives 0..1023 for 0..5 V
  }
  return (int)(sum / 16);
}

// Convert a raw ADC count (0..1023) to volts at the Arduino pin.
float countsToVolts(int counts) {
  return counts * VREF / 1023.0;
}

// Detect ONE press of the S2 button (with simple debouncing).
// Mechanical buttons "bounce" for a few milliseconds, which would look like
// many presses. We only accept a new press if 50 ms have passed.
bool ackButtonPressed() {
  static bool lastReading = HIGH;       // "static" = keeps its value between calls
  static unsigned long lastChangeMs = 0;
  static bool reported = false;

  bool reading = digitalRead(PIN_ACK_BTN);   // LOW = pressed (pull-up to 5 V)
  if (reading != lastReading) {
    lastChangeMs = millis();
    lastReading = reading;
    reported = false;
  }
  if (reading == LOW && !reported && (millis() - lastChangeMs) > 50) {
    reported = true;
    return true;
  }
  return false;
}

// Print one line of a fixed width on the LCD (pads with spaces so old
// characters are erased).
void lcdLine(uint8_t row, const char *text) {
  char buf[17];
  snprintf(buf, sizeof(buf), "%-16.16s", text);
  lcd.setCursor(0, row);
  lcd.print(buf);
}

// ---------------------------------------------------------------------------
// 5. MEASUREMENTS
// ---------------------------------------------------------------------------
void takeMeasurements() {
  busVolts = countsToVolts(readAveraged(PIN_VBUS)) * BUS_DIVIDER;

  // The DHT11 is slow (about 1 reading per second), so only ask it every 2 s.
  // Between readings we keep using the last good value.
  if (millis() - lastDhtMs >= DHT_PERIOD_MS || lastDhtMs == 0) {
    lastDhtMs = millis();
    float t = dht.readTemperature();   // degrees C
    float h = dht.readHumidity();      // percent relative humidity
    if (isnan(t) || isnan(h)) {        // isnan = "is not a number": the read failed
      if (dhtFails < 255) dhtFails++;
      if (dhtFails >= DHT_MAX_FAILS) tempSensorOK = false;
    } else {
      tempC = t;
      humidity = h;
      dhtFails = 0;
      tempSensorOK = true;
    }
  }
  breakerClosed = (digitalRead(PIN_STATUS) == HIGH);
}

// ---------------------------------------------------------------------------
// 6. DECISIONS  (the state machine rules)
// ---------------------------------------------------------------------------
void updateState() {
  bool ackPressed = ackEvent;     // was S2 pressed since the last check?
  ackEvent = false;

  switch (state) {

    case STATE_GRID_OK:
      if (tempC >= TEMP_TRIP_C) {
        digitalWrite(PIN_TRIP, HIGH);        // open the breaker through Q3
        state = STATE_TEMP_TRIP;
        alarmSilenced = false;
        peakBusVolts = busVolts;
      } else if (!breakerClosed) {
        // We did not ask for a trip, so the HARDWARE latch did it.
        state = STATE_HW_TRIP;
        alarmSilenced = false;
        peakBusVolts = busVolts;
      }
      break;

    case STATE_HW_TRIP:
      if (busVolts > peakBusVolts) peakBusVolts = busVolts;
      if (ackPressed) alarmSilenced = true;  // S2 only silences the alarm here;
                                             // the operator must flip S1 to
                                             // RESET and back to RUN to
                                             // release the hardware latch.
      if (breakerClosed) {                   // S1 released the hardware latch...
        if (busVolts >= SOTF_BLOCK_V) {
          // ...but the over-voltage is still there: SWITCH-ONTO-FAULT.
          // Open the breaker right away instead of waiting for the hardware
          // delay to trip it again.
          digitalWrite(PIN_TRIP, HIGH);
          state = STATE_SOTF_BLOCK;
        } else {
          state = STATE_GRID_OK;             // fault is gone: normal reclose
        }
      }
      break;

    case STATE_SOTF_BLOCK:
      // While D8 is HIGH, Q3 holds the gate low, so STATUS (D9) reads "open"
      // no matter what the latch is doing. We go only by the bus voltage here.
      if (busVolts > peakBusVolts) peakBusVolts = busVolts;
      if (ackPressed) alarmSilenced = true;
      if (tempSensorOK && tempC >= TEMP_TRIP_C) {
        state = STATE_TEMP_TRIP;             // D8 is already HIGH; just switch cause
      } else if (busVolts < SOTF_CLEAR_V) {
        digitalWrite(PIN_TRIP, LOW);         // release our hold on the breaker
        state = STATE_GRID_OK;               // if the latch tripped again meanwhile,
                                             // GRID_OK will see STATUS low and go
                                             // straight back to HW_TRIP
      }
      break;

    case STATE_TEMP_TRIP:
      if (ackPressed) {
        alarmSilenced = true;
        if (tempC <= TEMP_CLEAR_C) {         // only reclose once it has cooled down
          digitalWrite(PIN_TRIP, LOW);
          state = STATE_GRID_OK;
        }
      }
      break;
  }
}

// ---------------------------------------------------------------------------
// 7. OUTPUTS  (LEDs, buzzer, LCD)
// ---------------------------------------------------------------------------
void updateOutputs() {
  bool fault = (state != STATE_GRID_OK);

  digitalWrite(PIN_LED_OK,    fault ? LOW : HIGH);
  digitalWrite(PIN_LED_FAULT, fault ? HIGH : LOW);
  // Yellow LED: temperature high, or the sensor is not answering.
  digitalWrite(PIN_LED_WARN,  (tempC >= TEMP_WARN_C || !tempSensorOK) ? HIGH : LOW);

  // Beep on/off while a fault is active and not silenced.
  bool beepPhase = ((millis() / BEEP_PERIOD_MS) % 2) == 0;
  digitalWrite(PIN_BUZZER, (fault && !alarmSilenced && beepPhase) ? HIGH : LOW);

  // Line 1: live readings, e.g. "Bus:12.0V  25C"
  // Buffers are bigger than 16 on purpose; lcdLine() cuts the text to 16.
  char line1[24], line2[24], vtxt[10], ttxt[8];
  dtostrf(busVolts, 4, 1, vtxt);     // dtostrf = float to text (AVR has no %f in printf)
  if (tempSensorOK) dtostrf(tempC, 3, 0, ttxt);
  else              snprintf(ttxt, sizeof(ttxt), " --");
  snprintf(line1, sizeof(line1), "Bus:%sV %sC", vtxt, ttxt);
  lcdLine(0, line1);

  // Line 2: status message
  switch (state) {
    case STATE_GRID_OK:
      if (!tempSensorOK)        snprintf(line2, sizeof(line2), "TEMP SENSOR ERR");
      else if (tempC >= TEMP_WARN_C) snprintf(line2, sizeof(line2), "GRID OK TEMP HI");
      else                      snprintf(line2, sizeof(line2), "Status: GRID OK");
      break;
    case STATE_HW_TRIP:
      // alternate between the cause and the instruction every 2 seconds
      if ((millis() / 2000) % 2 == 0) {
        dtostrf(peakBusVolts, 4, 1, vtxt);
        snprintf(line2, sizeof(line2), "OV TRIP pk%sV", vtxt);
      } else {
        snprintf(line2, sizeof(line2), "Flip S1 RST>RUN");
      }
      break;
    case STATE_SOTF_BLOCK:
      if ((millis() / 2000) % 2 == 0) {
        snprintf(line2, sizeof(line2), "RESET BLOCKED");
      } else {
        dtostrf(SOTF_CLEAR_V, 4, 1, vtxt);
        snprintf(line2, sizeof(line2), "Lower bus<%sV", vtxt);
      }
      break;
    case STATE_TEMP_TRIP:
      if (tempC > TEMP_CLEAR_C) snprintf(line2, sizeof(line2), "TEMP TRIP-COOL");
      else                      snprintf(line2, sizeof(line2), "Cool: press S2");
      break;
  }
  lcdLine(1, line2);
}

// ---------------------------------------------------------------------------
// 8. SERIAL TELEMETRY  (open Tools -> Serial Plotter at 115200 baud)
// ---------------------------------------------------------------------------
void sendTelemetry() {
  // label:value pairs separated by commas -> the Serial Plotter draws one
  // line per label. Copy the Serial Monitor text into Excel for the report.
  Serial.print("BusV:");     Serial.print(busVolts, 2);
  Serial.print(",TempC:");   Serial.print(tempC, 1);
  Serial.print(",Humid:");   Serial.print(humidity, 0);
  Serial.print(",Breaker:"); Serial.print(breakerClosed ? 1 : 0);
  Serial.print(",State:");   Serial.println((int)state);
}

// ---------------------------------------------------------------------------
// 9. setup() runs ONCE when the board powers up or is reset
// ---------------------------------------------------------------------------
void setup() {
  pinMode(PIN_ACK_BTN, INPUT_PULLUP);   // button to GND, internal pull-up resistor
  pinMode(PIN_STATUS, INPUT);
  pinMode(PIN_LED_FAULT, OUTPUT);
  pinMode(PIN_LED_WARN, OUTPUT);
  pinMode(PIN_LED_OK, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_TRIP, OUTPUT);
  digitalWrite(PIN_TRIP, LOW);          // do NOT trip on power-up

  Serial.begin(115200);
  lcd.begin(16, 2);                     // 16 columns, 2 rows
  dht.begin();
  lcdLine(0, "Grid Protection");
  lcdLine(1, "Unit starting...");
  delay(1500);                          // the only delay(): just a splash screen

  takeMeasurements();
  if (!breakerClosed) {
    state = STATE_HW_TRIP;              // latch may power up tripped: press S1
  }
}

// ---------------------------------------------------------------------------
// 10. loop() runs FOREVER, over and over
//     We use millis() timers instead of delay() so the program never "freezes"
//     and can react to the button at any moment.
// ---------------------------------------------------------------------------
void loop() {
  unsigned long now = millis();

  // Check the button on EVERY pass so even a quick press is never missed.
  if (ackButtonPressed()) ackEvent = true;

  if (now - lastSampleMs >= SAMPLE_PERIOD_MS) {
    lastSampleMs = now;
    takeMeasurements();
    updateState();
    updateOutputs();
  }

  if (now - lastSerialMs >= SERIAL_PERIOD_MS) {
    lastSerialMs = now;
    sendTelemetry();
  }
}
