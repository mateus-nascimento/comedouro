#include <SoftwareSerial.h>
#include <Servo.h>
#include <stdint.h>
#include <string.h>

// Placa-alvo: Arduino Nano V3 (ATmega328P, 5 V).
// O mapeamento D2/D3/D10/LED_BUILTIN também funciona no Uno.
// =====================================================
// Configuração de Hardware
// =====================================================
constexpr byte RFID_RX_PIN = 2;
constexpr byte RFID_TX_PIN = 3;      // Não utilizado, exigido pelo SoftwareSerial
constexpr byte PIR_PIN = 4;
constexpr byte SERVO_PIN = 10;
constexpr byte STATUS_LED_PIN = LED_BUILTIN;

// =====================================================
// Configuração do Servo
// =====================================================
constexpr int SERVO_OPEN_ANGLE = 105;
constexpr int SERVO_CLOSED_ANGLE = 0;

constexpr int SERVO_STEP = 2;
constexpr unsigned long SERVO_STEP_INTERVAL_MS = 20;
constexpr unsigned long MOTION_OPEN_MS = 120000UL;
constexpr unsigned long SNOW_OPEN_MS = 240000UL;
constexpr unsigned long PET_CLOSE_LOCK_MS = 120000UL;

// =====================================================
// Configuração RFID
// =====================================================
constexpr unsigned long DEBOUNCE_MS = 3000UL;

constexpr uint8_t START_BYTE = 0xAA;
constexpr uint8_t END_BYTE = 0xBB;

constexpr size_t MAX_PACKET_SIZE = 64;
constexpr unsigned long BYTE_TIMEOUT_MS = 200;

constexpr int NATIONAL_DEC_WIDTH = 11;

// =====================================================
// Tags cadastradas
// =====================================================
constexpr char TAG_LILITH[] = "900200000014611";
constexpr char TAG_SNOW[]   = "900200000014659";
constexpr char TAG_SOPHIE[] = "900200000014691";

// =====================================================
// Objetos
// =====================================================
SoftwareSerial rfidSerial(RFID_RX_PIN, RFID_TX_PIN);
Servo doorServo;

// =====================================================
// Estado da Porta
// =====================================================
bool doorOpen = false;
unsigned long openUntil = 0;
unsigned long pirLockUntil = 0;
bool previousPirState = false;

// =====================================================
// Estado do Servo
// =====================================================
int currentServoAngle = SERVO_CLOSED_ANGLE;
int targetServoAngle = SERVO_CLOSED_ANGLE;

unsigned long lastServoUpdateTime = 0;

// =====================================================
// Controle de Debounce RFID
// =====================================================
char lastProcessedTag[32] = "";
unsigned long lastProcessedTime = 0;

// =====================================================
// Leitura não-bloqueante do pacote RFID
// =====================================================
enum class PacketReadState
{
    Idle,
    Reading
};

struct RfidReaderState
{
    PacketReadState state = PacketReadState::Idle;
    uint8_t buffer[MAX_PACKET_SIZE];
    size_t length = 0;
    unsigned long lastByteTime = 0;
};

RfidReaderState rfidReaderState;

// =====================================================

void setup()
{
    Serial.begin(115200);
    
    pinMode(STATUS_LED_PIN, OUTPUT);
    digitalWrite(STATUS_LED_PIN, LOW);
    pinMode(PIR_PIN, INPUT);

    rfidSerial.begin(9600);

    doorServo.attach(SERVO_PIN);
    doorServo.write(currentServoAngle);
}

void loop()
{
    updatePir();
    updateDoorTimer();
    updateServoPosition();
    if (doorOpen)
    {
        pollRfid();
    }
}

void updatePir()
{
    const bool pirActive = digitalRead(PIR_PIN) == HIGH;
    const unsigned long now = millis();

    // Conta uma detecção por transição LOW->HIGH, sem renovar enquanto o PIR
    // mantém a saída HIGH. Uma nova transição durante a abertura renova 2 min.
    if (pirActive && !previousPirState && !isTimeActive(now, pirLockUntil))
    {
        requestDoorOpen();
        openUntil = now + MOTION_OPEN_MS;
    }

    previousPirState = pirActive;
}

bool isTimeActive(unsigned long now, unsigned long deadline)
{
    return deadline != 0 && static_cast<long>(deadline - now) > 0;
}

void updateDoorTimer()
{
    const unsigned long now = millis();
    if (doorOpen && openUntil != 0 && !isTimeActive(now, openUntil))
    {
        openUntil = 0;
        requestDoorClose();
    }
}

// =====================================================
// RFID
// =====================================================

void pollRfid()
{
    uint8_t packet[MAX_PACKET_SIZE];
    size_t length = 0;

    if (!pollPacketReader(rfidReaderState, packet, length))
    {
        return;
    }

    char tag[32];

    if (!extractTag(packet, length, tag, sizeof(tag)))
    {
        return;
    }

    if (isDebounced(tag))
    {
        return;
    }

    rememberProcessedTag(tag);
    handleDetectedTag(tag);
}

void handleDetectedTag(const char *tag)
{

    digitalWrite(STATUS_LED_PIN, HIGH);

    // Snow apenas abre.
    // Se já estiver totalmente aberta, não faz nada.
    if (strcmp(tag, TAG_SNOW) == 0)
    {
        requestDoorOpen();
        openUntil = millis() + SNOW_OPEN_MS;
    }
    else
    {
        // Lilith e Sophie fecham e bloqueiam novas aberturas por movimento.
        requestDoorClose();
        openUntil = 0;
        pirLockUntil = millis() + PET_CLOSE_LOCK_MS;
    }

    digitalWrite(STATUS_LED_PIN, LOW);
}

// =====================================================
// Controle da Porta
// =====================================================

bool isDoorAtOpenPosition()
{
    return currentServoAngle == SERVO_OPEN_ANGLE
        && targetServoAngle == SERVO_OPEN_ANGLE;
}

bool isDoorAtClosedPosition()
{
    return currentServoAngle == SERVO_CLOSED_ANGLE
        && targetServoAngle == SERVO_CLOSED_ANGLE;
}

void requestDoorOpen()
{
    targetServoAngle = SERVO_OPEN_ANGLE;
    doorOpen = true;
}

void requestDoorClose()
{
    targetServoAngle = SERVO_CLOSED_ANGLE;
    doorOpen = false;
}

// =====================================================
// Movimento Suave do Servo
// =====================================================

void updateServoPosition()
{
    if (currentServoAngle == targetServoAngle)
    {
        return;
    }

    if (millis() - lastServoUpdateTime < SERVO_STEP_INTERVAL_MS)
    {
        return;
    }

    lastServoUpdateTime = millis();

    moveServoOneStep();

    doorServo.write(currentServoAngle);
}

void moveServoOneStep()
{
    if (currentServoAngle < targetServoAngle)
    {
        currentServoAngle += SERVO_STEP;

        if (currentServoAngle > targetServoAngle)
        {
            currentServoAngle = targetServoAngle;
        }
    }
    else
    {
        currentServoAngle -= SERVO_STEP;

        if (currentServoAngle < targetServoAngle)
        {
            currentServoAngle = targetServoAngle;
        }
    }
}

// =====================================================
// Debounce
// =====================================================

bool isDebounced(const char *tag)
{
    if (strcmp(tag, lastProcessedTag) != 0)
    {
        return false;
    }

    return (millis() - lastProcessedTime) < DEBOUNCE_MS;
}

void rememberProcessedTag(const char *tag)
{
    strncpy(lastProcessedTag, tag, sizeof(lastProcessedTag));
    lastProcessedTag[sizeof(lastProcessedTag) - 1] = '\0';
    lastProcessedTime = millis();
}

// =====================================================
// Leitura do pacote RFID
// =====================================================

void resetPacketReader(RfidReaderState &reader)
{
    reader.state = PacketReadState::Idle;
    reader.length = 0;
}

bool pollPacketReader(RfidReaderState &reader, uint8_t *buffer, size_t &length)
{
    length = 0;

    if (reader.state == PacketReadState::Idle)
    {
        while (rfidSerial.available())
        {
            int value = rfidSerial.read();

            if (value == START_BYTE)
            {
                reader.buffer[0] = START_BYTE;
                reader.length = 1;
                reader.lastByteTime = millis();
                reader.state = PacketReadState::Reading;
                break;
            }
        }

        return false;
    }

    while (rfidSerial.available())
    {
        int value = rfidSerial.read();

        if (reader.length >= MAX_PACKET_SIZE)
        {
            resetPacketReader(reader);
            return false;
        }

        reader.buffer[reader.length++] = value;
        reader.lastByteTime = millis();

        if (value == END_BYTE)
        {
            length = reader.length;
            memcpy(buffer, reader.buffer, length);
            resetPacketReader(reader);
            return true;
        }
    }

    if (millis() - reader.lastByteTime > BYTE_TIMEOUT_MS)
    {
        resetPacketReader(reader);
    }

    return false;
}

// =====================================================
// Conversão do pacote para Tag
// =====================================================

bool extractTag(const uint8_t *packet, size_t length, char *tag, size_t tagSize)
{
    uint16_t country = 0;
    uint64_t national = 0;

    if (!parsePacket(packet, length, country, national))
    {
        return false;
    }

    buildTag(country, national, tag, tagSize);

    return true;
}

bool parsePacket(const uint8_t *packet, size_t length, uint16_t &country, uint64_t &national)
{
    if (length < 13)
    {
        return false;
    }

    country = (packet[4] << 8) | packet[5];

    national = 0;

    for (int i = 6; i <= 10; i++)
    {
        national <<= 8;
        national |= packet[i];
    }

    return true;
}

void buildTag(uint16_t country, uint64_t national, char *tag, size_t tagSize)
{
    char countryString[8];
    char nationalString[32];

    u16ToString(country, countryString, sizeof(countryString));
    nationalToString(national, nationalString, sizeof(nationalString));

    snprintf(tag, tagSize, "%s%s", countryString, nationalString);
}

// =====================================================
// Conversões
// =====================================================

void u16ToString(uint16_t value, char *output, size_t size)
{
    u64ToString(value, output, size);
}

void u64ToString(uint64_t value, char *output, size_t size)
{
    if (value == 0)
    {
        strncpy(output, "0", size);
        return;
    }

    char buffer[32];
    int index = 0;

    while (value > 0)
    {
        buffer[index++] = '0' + (value % 10);
        value /= 10;
    }

    for (int i = 0; i < index; i++)
    {
        output[i] = buffer[index - i - 1];
    }

    output[index] = '\0';
}

void nationalToString(uint64_t national, char *output, size_t size)
{
    if (size == 0)
    {
        return;
    }

    char number[32];

    u64ToString(national, number, sizeof(number));

    int length = strlen(number);
    int padding = NATIONAL_DEC_WIDTH - length;

    if (padding < 0)
    {
        padding = 0;
    }

    if (static_cast<size_t>(length + padding) >= size)
    {
        output[0] = '\0';
        return;
    }

    memset(output, '0', padding);
    strcpy(output + padding, number);
}
