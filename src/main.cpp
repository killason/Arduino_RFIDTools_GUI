#include <Arduino.h>
#include <SPI.h>
#include <MFRC522.h>

// ------------------ Пины SPI/RC522 ------------------
static const uint8_t PIN_SS  = 10; // SDA на RC522
static const uint8_t PIN_RST = 9;  // RST на RC522

MFRC522 rfid(PIN_SS, PIN_RST);

/*
 * Порядок чтения файла:
 * 1. Пины и вход в прошивку: setup() и loop().
 * 2. Общие утилиты: форматирование вывода и разбор аргументов.
 * 3. Обработчики операций с меткой и их вспомогательные функции.
 * 4. Диспетчер команд Serial: processLine().
 *
 * Если ищешь связь с GUI: loop() собирает команды, processLine() выбирает
 * обработчик, а обработчик возвращает результат в Serial.
 * Обычное чтение, диагностика, параметры доступа и операции записи
 * отмечены отдельными заголовками ниже.
 */

// ------------------ Вход в прошивку ------------------
// Только объявления функций, нужных setup() и loop() до их определений ниже.
static void keysResetDefaults();
static void processLine(const String& line);
static String inbuf; // Незавершённая строка, полученная из Serial.
static bool discardLongLine = false;

// Поднимает Serial и SPI, затем запускает считыватель и печатает версию для GUI.
void setup() {
  Serial.begin(115200);
  while (!Serial) { ; }

  SPI.begin();
  rfid.PCD_Init();

  Serial.println(F("OK VERSION 1.0.0"));
  Serial.println(F("  I  - Identify (UID/SAK/Type + soft magic-check)"));
  Serial.println(F("  D  - Diagnostic (UID/UID size/ATQA/SAK/Type + magic-check)"));
  Serial.println(F("  M  - Magic test (multi-variant backdoor check)"));
  Serial.println(F("  M2 - Magic test Gen2 (safe WRITE same Block0)"));
  Serial.println(F("  R  - Read full dump (0..15) with C-bits"));
  Serial.println(F("  R2 - Read full dump + semantic permissions"));
  Serial.println(F("  P  - Print permissions (C-bits) for all sectors"));
  Serial.println(F("  P2 - Print semantic permissions for all sectors"));
  Serial.println(F("  RB <blk>  - Read block (0..63)"));
  Serial.println(F("  RS <sec>  - Read sector (0..15)"));
  Serial.println(F("  KS   - Show key slots"));
  Serial.println(F("  KF i HEX12 - Fill slot i with 12 hex"));
  Serial.println(F("  KCLR - Reset key slots to defaults"));
  Serial.println(F("  WB <blk> <32HEX> - Write data block if allowed by C-bits"));
  Serial.println(F("  KLOAD COMMON - Load common keys to slots"));
  Serial.println(F("  KSCAN - Try all sectors and report working slots (A/B)"));
  Serial.println(F("  WT <sec> <KA|-> <AB|-> <GP|-> <KB|->  - Write sector trailer (safe)"));
  Serial.println(F("  WUID <8hex> [KEEP|MANUF <22hex>|ZERO] - Write UID, BCC auto"));
  Serial.println(F("  RECOVER  - Reset RF & reselect card (fixes NoCard after ops)"));
  Serial.println();

  keysResetDefaults();
}

// Собираем строки команд по LF; CR от терминалов с CRLF пропускаем.
void loop() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      if (discardLongLine) Serial.println(F("ERR Arg"));
      else processLine(inbuf);
      inbuf = "";
      discardLongLine = false;
    } else if (!discardLongLine) {
      if (inbuf.length() >= 128) {
        // Пропускаем всю длинную строку, включая её хвост, до следующего LF.
        inbuf = "";
        discardLongLine = true;
      } else {
        inbuf += c;
      }
    }
  }
}

// ------------------ Утилиты печати ------------------
// Печатает один байт как две шестнадцатеричные цифры с ведущим нулём.
static void printHexByte(uint8_t b) {
  if (b < 0x10) Serial.print('0');
  Serial.print(b, HEX);
}

// Печатает байты через разделитель, без разделителя после последнего байта.
static void printHexArray(const uint8_t* data, size_t len, char sep=' ') {
  for (size_t i = 0; i < len; i++) {
    printHexByte(data[i]);
    if (i + 1 != len) Serial.print(sep);
  }
}

// --- Простой парсер аргументов для команд ---
static String gArgLine;
static size_t gArgPos = 0;

// Разделители, которые распознаёт парсер аргументов Serial.
static inline bool isSpaceCh(char c){ return c==' '||c=='\t'||c=='\r'||c=='\n'; }

// Запоминает аргументы новой команды и сбрасывает позицию разбора.
static void setArgLine(const String& s){ gArgLine = s; gArgPos = 0; }

// Пропускает разделители и возвращает очередное слово; пустая строка означает конец.
static String nextToken(){
  while (gArgPos < gArgLine.length() && isSpaceCh(gArgLine[gArgPos])) gArgPos++;
  size_t start = gArgPos;
  while (gArgPos < gArgLine.length() && !isSpaceCh(gArgLine[gArgPos])) gArgPos++;
  if (gArgPos <= start) return String("");
  return gArgLine.substring(start, gArgPos);
}

// Возвращает оставшийся текст после разделителей, не дробя его на слова.
static String restOfLine(){
  while (gArgPos < gArgLine.length() && isSpaceCh(gArgLine[gArgPos])) gArgPos++;
  if (gArgPos >= gArgLine.length()) return String("");
  return gArgLine.substring(gArgPos);
}

static bool gAutoLoadCommonOnFail = true;

static bool parseHexN(const String& s, byte* out, int nbytes){
  if ((int)s.length()!=nbytes*2) return false;
  auto hn=[](char c)->int{ if(c>='0'&&c<='9')return c-'0'; if(c>='A'&&c<='F')return 10+(c-'A'); if(c>='a'&&c<='f')return 10+(c-'a'); return -1;};
  for(int i=0;i<nbytes;i++){ int hi=hn(s[2*i]); int lo=hn(s[2*i+1]); if(hi<0||lo<0) return false; out[i]=(byte)((hi<<4)|lo); }
  return true;
}

static inline void rfidCleanup() {
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}

static inline uint8_t uidBCC(const uint8_t uid4[4]) {
  return uid4[0] ^ uid4[1] ^ uid4[2] ^ uid4[3];
}



// Хранение параметров аутентификации. Это отдельный блок от разборщика Serial.
// ---- Редактируемые слоты ключей ----
struct KeySlot {
  byte key[6];
  char name[8];   // метка для вывода
};
static KeySlot KEY_SLOTS[8];

static void keysResetDefaults() {
  // slot 0: FF FF FF FF FF FF
  for (int i=0; i<6; i++) { KEY_SLOTS[0].key[i] = 0xFF; }
  strcpy(KEY_SLOTS[0].name, "FF..");

  // slot 1: A0..A5
  byte a0[6] = {0xA0,0xA1,0xA2,0xA3,0xA4,0xA5};
  memcpy(KEY_SLOTS[1].key, a0, 6);
  strcpy(KEY_SLOTS[1].name, "A0..");

  // slot 2: 00..00
  memset(KEY_SLOTS[2].key, 0, 6);
  strcpy(KEY_SLOTS[2].name, "00..");

  // остальные пустые
  for (int s=3; s<8; s++) {
    memset(KEY_SLOTS[s].key, 0, 6);
    strcpy(KEY_SLOTS[s].name, "(empty)");
  }
}

static void keysLoadCommon() {
  // Популярные ключи (можно расширить список по необходимости)
  const byte COMMON[][6] = {
    {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF}, // FF..
    {0x00,0x00,0x00,0x00,0x00,0x00}, // 00..
    {0xA0,0xA1,0xA2,0xA3,0xA4,0xA5}, // A0..A5
    {0xD3,0xF7,0xD3,0xF7,0xD3,0xF7}, // D3F7..
    {0xA1,0xB2,0xC3,0xD4,0xE5,0xF6}, // A1B2..
    {0xB0,0xB1,0xB2,0xB3,0xB4,0xB5}, // B0..B5
    {0x1A,0x2B,0x3C,0x4D,0x5E,0x6F}, // 1A2B..
    {0xAA,0xBB,0xCC,0xDD,0xEE,0xFF}  // AABB..
  };
  const char* NAMES[] = {"FF..","00..","A0..","D3F7","A1B2","B0..","1A2B","AABB"};

  for (int s=0; s<8; ++s) {
    memcpy(KEY_SLOTS[s].key, COMMON[s], 6);
    strncpy(KEY_SLOTS[s].name, NAMES[s], sizeof(KEY_SLOTS[s].name));
    KEY_SLOTS[s].name[sizeof(KEY_SLOTS[s].name)-1] = '\0';
  }
}

// утилита: печать ключа
static void printKey6(const byte k[6]) {
  for (int i=0;i<6;i++){ if(k[i]<0x10) Serial.print('0'); Serial.print(k[i],HEX); if(i!=5) Serial.print(' '); }
}


// MIFARE Classic 1K: в секторе четыре блока, нумерация с нуля.
static inline uint8_t sectorFirstBlock(uint8_t sector) { return sector * 4; }

// ---- Печать 16 байт блока ----
// Форматирует 16 байт блока одной строкой; метку не опрашивает.
static void printBlock16(const byte *b) {
  for (int i=0;i<16;i++) {
    if (b[i] < 0x10) Serial.print('0');
    Serial.print(b[i], HEX);
    if (i!=15) Serial.print(' ');
  }
  Serial.println();
}

// Попытка аутентификации для указанного блока выбранным ключом (MFRC522::PICC_CMD_MF_AUTH_KEY_A/B)
static bool tryAuth(uint8_t block, MFRC522::MIFARE_Key &key, bool useKeyA) {
  MFRC522::StatusCode st = rfid.PCD_Authenticate(
      useKeyA ? MFRC522::PICC_CMD_MF_AUTH_KEY_A : MFRC522::PICC_CMD_MF_AUTH_KEY_B,
      block, &key, &(rfid.uid));
  return (st == MFRC522::STATUS_OK);
}

// Перебор всех слотов KEY_SLOTS для конкретного блока.
// Возвращает true при успехе и сообщает, какой ключ и тип (A/B) сработал.
static bool authBlockAny(uint8_t block,
                         const char*& outUsedKeyName,
                         bool& outUsedA,
                         int* outUsedSlot /*optional*/ = nullptr)
{
  auto tryAll = [&](void)->bool {
    MFRC522::MIFARE_Key key;
    for (int s = 0; s < 8; ++s) {
      memcpy(key.keyByte, KEY_SLOTS[s].key, 6);
      auto stA = rfid.PCD_Authenticate(MFRC522::PICC_CMD_MF_AUTH_KEY_A, block, &key, &(rfid.uid));
      if (stA == MFRC522::STATUS_OK) { outUsedKeyName = KEY_SLOTS[s].name; outUsedA = true;  if (outUsedSlot) *outUsedSlot = s; return true; }
      auto stB = rfid.PCD_Authenticate(MFRC522::PICC_CMD_MF_AUTH_KEY_B, block, &key, &(rfid.uid));
      if (stB == MFRC522::STATUS_OK) { outUsedKeyName = KEY_SLOTS[s].name; outUsedA = false; if (outUsedSlot) *outUsedSlot = s; return true; }
    }
    return false;
  };

  if (tryAll()) return true;

  if (gAutoLoadCommonOnFail) {
    // единоразовая автодогрузка — не ломаем пользовательские слоты, просто перезаполняем быструю обойму
    keysLoadCommon();
    if (tryAll()) return true;
  }
  return false;
}


static bool authBlockAny(uint8_t block, bool& outUsedA) {
  const char* dummyName = nullptr;
  return authBlockAny(block, dummyName, outUsedA, nullptr);
}


// Чтение блока (16 байт) после успешной аутентификации
// Читает один блок после выполненной аутентификации. На успехе заполняет 16 байт out16.
static bool readBlock(uint8_t block, byte *out16) {
  byte len = 18; // библиотека просит буфер >= 18
  MFRC522::StatusCode st = rfid.MIFARE_Read(block, out16, &len);
  return (st == MFRC522::STATUS_OK && len >= 16);
}

// Возвращает true, если удалось аутентифицировать сектор (по первому блоку сектора).
// outUsedKeyName — строка-метка ключа (для лога), outUsedA — использован ли Key A.
static bool authSectorAny(uint8_t sector, const char*& outUsedKeyName, bool& outUsedA) {
  uint8_t blk = sectorFirstBlock(sector);
  MFRC522::MIFARE_Key key;

  for (int s=0; s<8; ++s) {
    memcpy(key.keyByte, KEY_SLOTS[s].key, 6);
    // пробуем как Key A
    MFRC522::StatusCode stA = rfid.PCD_Authenticate(MFRC522::PICC_CMD_MF_AUTH_KEY_A, blk, &key, &(rfid.uid));
    if (stA == MFRC522::STATUS_OK) { outUsedKeyName = KEY_SLOTS[s].name; outUsedA = true; return true; }
    // и как Key B
    MFRC522::StatusCode stB = rfid.PCD_Authenticate(MFRC522::PICC_CMD_MF_AUTH_KEY_B, blk, &key, &(rfid.uid));
    if (stB == MFRC522::STATUS_OK) { outUsedKeyName = KEY_SLOTS[s].name; outUsedA = false; return true; }
  }
  return false;
}

// Повторно выбирает метку после сбоя связи. Возвращает true при успешном выборе.
static bool recoverAndReselect(uint8_t tries = 6, uint16_t waitMs = 6) {
  // Снять любые «залипшие» состояния
  rfid.PCD_StopCrypto1();
  rfid.PICC_HaltA();
  delay(2);

  // Полный софт-ресет и повторная инициализация RF части
  rfid.PCD_Reset();
  rfid.PCD_AntennaOff(); delay(2); rfid.PCD_AntennaOn(); delay(2);
  rfid.PCD_Init();           // включает антенну
  delay(5);

  // Несколько попыток найти и выбрать карту
  for (uint8_t i=0; i<tries; ++i) {
    if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) {
      return true;           // переселект успешен
    }
    delay(waitMs);
  }
  return false;              // карта не найдена/не ответила
}



// Проверяет наличие метки и читает UID; при неудаче отвечает ERR NoCard.
static bool ensureCardAndUid() {
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    Serial.println(F("ERR NoCard"));
    return false;
  }
  return true;
}

// Принимает только непустой десятичный номер в заданном диапазоне.
static bool parseReadIndex(const String& args, uint8_t maxIndex, uint8_t& index) {
  if (!args.length()) return false;
  uint16_t value = 0;
  for (unsigned int i = 0; i < args.length(); ++i) {
    const char ch = args[i];
    if (ch < '0' || ch > '9') return false;
    value = value * 10u + static_cast<unsigned int>(ch - '0');
    if (value > maxIndex) return false;
  }
  index = static_cast<uint8_t>(value);
  return true;
}

// Разбирает номер блока и выводит результат чтения в существующем формате Serial.
static void cmdReadBlock(const String& args) {
  // Парсим номер блока
  uint8_t blk;
  if (!parseReadIndex(args, 63, blk)) { Serial.println(F("ERR Arg")); return; }

  if (!ensureCardAndUid()) return;

  bool usedKeyA = true;
  if (!authBlockAny((uint8_t)blk, usedKeyA)) {
    Serial.println(F("ERR Auth"));
    rfid.PICC_HaltA(); rfid.PCD_StopCrypto1();
    return;
  }

  byte data[18] = {0};
  if (!readBlock((uint8_t)blk, data)) {
    Serial.println(F("ERR Read"));
  } else {
    Serial.print(F("OK RB ")); Serial.print(blk); Serial.print(F(": "));
    printBlock16(data);
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}

// Разбирает номер сектора и выводит данные его блоков в существующем формате Serial.
static void cmdReadSector(const String& args) {
  uint8_t sec;
  if (!parseReadIndex(args, 15, sec)) { Serial.println(F("ERR Arg")); return; }

  if (!ensureCardAndUid()) return;

  uint8_t firstBlk = sectorFirstBlock((uint8_t)sec);

  // Аутентифицируемся по первому блоку сектора (подходит для всего сектора)
  bool usedKeyA = true;
  if (!authBlockAny(firstBlk, usedKeyA)) {
    Serial.println(F("ERR Auth"));
    rfid.PICC_HaltA(); rfid.PCD_StopCrypto1();
    return;
  }

  Serial.print(F("OK RS ")); Serial.println(sec);
  for (uint8_t i=0; i<4; i++) {
    uint8_t blk = firstBlk + i;
    byte data[18] = {0};
    if (readBlock(blk, data)) {
      Serial.print(F("Blk ")); if (blk<10) Serial.print('0'); Serial.print(blk); Serial.print(F(": "));
      printBlock16(data);
    } else {
      Serial.print(F("Blk ")); Serial.print(blk); Serial.println(F(": ERR Read"));
    }
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();

  Serial.println(F("OK RS END"));  
}



// Отдельная секция специализированной диагностики; обычный обмен с GUI см. в processLine().
// Граница секции: специализированные проверки меток.
// ------------------ Magic UID check ------------------
// Статус «мягкой» проверки
enum class MagicCheck : uint8_t { UNKNOWN, PROBABLY_NO, POSSIBLE };

// Выводит уже полученный диагностический результат; сам считыватель не опрашивает.
static void printMagicCheck(MagicCheck mc) {
  switch (mc) {
    case MagicCheck::UNKNOWN:     Serial.println(F("MagicUID: UNKNOWN")); break;
    case MagicCheck::PROBABLY_NO: Serial.println(F("MagicUID: PROBABLY_NO")); break;
    case MagicCheck::POSSIBLE:    Serial.println(F("MagicUID: POSSIBLE (Gen1A backdoor ACK)")); break;
  }
}

/*
  Попытка открыть backdoor «магической» MIFARE Classic Gen1A:

  Последовательность (самая распространённая):
   1) HALT (стандартный ISO14443A): 50 00 + CRC_A → карта уходит в HALT
   2) Отправить 0x40 (БЕЗ CRC, 7-битовая посылка) → ожидать ACK 0x0A
   3) Отправить 0x43 (БЕЗ CRC, 8 бит) → ожидать ACK 0x0A
  После этого карта обычно принимает запись блока 0.
  Здесь мы НИЧЕГО НЕ ПИШЕМ — только проверяем, получаем ли два ACK.

  Реализация нюансов RC522:
   - Отключаем автоматический CRC (TxModeReg/RxModeReg)
   - Настраиваем BitFramingReg для 7 бит (при отправке 0x40)
   - Используем PCD_TransceiveData (низкоуровневую передачу)
   - Восстанавливаем регистры после проверки

  Возвращает: POSSIBLE при двух ACK 0x0A, иначе PROBABLY_NO
*/

static MFRC522::StatusCode transceiveRaw(uint8_t *send, uint8_t sendLen, uint8_t *recv, uint8_t *recvLen) {
  return rfid.PCD_TransceiveData(send, sendLen, recv, recvLen, nullptr, 0, false);
}

static bool send40_7bit_expect0A() {
  // Сохраним BitFraming и выставим 7 бит передачи
  uint8_t bf = rfid.PCD_ReadRegister(MFRC522::BitFramingReg);
  rfid.PCD_WriteRegister(MFRC522::BitFramingReg, (bf & 0xF8) | 0x07);

  uint8_t cmd = 0x40;
  uint8_t resp[4]; uint8_t respLen = sizeof(resp);
  auto st = transceiveRaw(&cmd, 1, resp, &respLen);
  // Вернём 8-битный режим
  rfid.PCD_WriteRegister(MFRC522::BitFramingReg, (bf & 0xF8) | 0x00);
  return (st == MFRC522::STATUS_OK && respLen >= 1 && resp[0] == 0x0A);
}

static bool send43_expect0A() {
  uint8_t cmd = 0x43;
  uint8_t resp[4]; uint8_t respLen = sizeof(resp);
  auto st = transceiveRaw(&cmd, 1, resp, &respLen);
  return (st == MFRC522::STATUS_OK && respLen >= 1 && resp[0] == 0x0A);
}

static void prepareRawNoCRC(uint8_t &txModeReg, uint8_t &rxModeReg, uint8_t &bitFraming, uint8_t &txControl) {
  txModeReg  = rfid.PCD_ReadRegister(MFRC522::TxModeReg);
  rxModeReg  = rfid.PCD_ReadRegister(MFRC522::RxModeReg);
  bitFraming = rfid.PCD_ReadRegister(MFRC522::BitFramingReg);
  txControl  = rfid.PCD_ReadRegister(MFRC522::TxControlReg);

  // антенна включена
  rfid.PCD_SetRegisterBitMask(MFRC522::TxControlReg, 0x03);
  // CRC OFF
  rfid.PCD_ClearRegisterBitMask(MFRC522::TxModeReg, 0x80);
  rfid.PCD_ClearRegisterBitMask(MFRC522::RxModeReg, 0x80);
}

static void restoreRawRegs(uint8_t txModeReg, uint8_t rxModeReg, uint8_t bitFraming, uint8_t txControl) {
  rfid.PCD_WriteRegister(MFRC522::TxModeReg, txModeReg);
  rfid.PCD_WriteRegister(MFRC522::RxModeReg, rxModeReg);
  rfid.PCD_WriteRegister(MFRC522::BitFramingReg, bitFraming);
  rfid.PCD_WriteRegister(MFRC522::TxControlReg, txControl);
}

static bool doHLTA() {
  // стандартный HALT
  auto st = rfid.PICC_HaltA();
  delay(2);
  return (st == MFRC522::STATUS_OK || st == MFRC522::STATUS_COLLISION || st == MFRC522::STATUS_ERROR);
}

static void wakeupA() {
  uint8_t atqa[2]; uint8_t len = 2;
  rfid.PICC_WakeupA(atqa, &len);
  delay(2);
}

static bool magicTryVariant_A() {
  Serial.println(F("VAR A: HLTA -> 0x40(7bit) -> 0x43"));
  if (!doHLTA()) Serial.println(F("  note: HLTA not strictly OK, continuing"));
  uint8_t t1,t2,t3,t4; prepareRawNoCRC(t1,t2,t3,t4);
  bool ok40 = send40_7bit_expect0A();
  Serial.print(F("  0x40 ACK: ")); Serial.println(ok40 ? F("OK") : F("FAIL"));
  bool ok43 = false;
  if (ok40) {
    ok43 = send43_expect0A();
    Serial.print(F("  0x43 ACK: ")); Serial.println(ok43 ? F("OK") : F("FAIL"));
  }
  restoreRawRegs(t1,t2,t3,t4);
  return ok40 && ok43;
}

static bool magicTryVariant_B() {
  Serial.println(F("VAR B: HLTA -> 0x40(7bit) -> 0x43 -> 0x43"));
  if (!doHLTA()) Serial.println(F("  note: HLTA not strictly OK, continuing"));
  uint8_t t1,t2,t3,t4; prepareRawNoCRC(t1,t2,t3,t4);
  bool ok40 = send40_7bit_expect0A();
  Serial.print(F("  0x40 ACK: ")); Serial.println(ok40 ? F("OK") : F("FAIL"));
  bool ok431 = false, ok432 = false;
  if (ok40) {
    ok431 = send43_expect0A();
    Serial.print(F("  0x43#1 ACK: ")); Serial.println(ok431 ? F("OK") : F("FAIL"));
    if (ok431) {
      ok432 = send43_expect0A();
      Serial.print(F("  0x43#2 ACK: ")); Serial.println(ok432 ? F("OK") : F("FAIL"));
    }
  }
  restoreRawRegs(t1,t2,t3,t4);
  return ok40 && ok431 && ok432;
}

static bool magicTryVariant_C() {
  Serial.println(F("VAR C: HLTA -> WUPA -> HLTA -> 0x40(7bit) -> 0x43"));
  if (!doHLTA()) Serial.println(F("  note: HLTA not strictly OK, continuing"));
  wakeupA();
  if (!doHLTA()) Serial.println(F("  note: 2nd HLTA not strictly OK, continuing"));
  uint8_t t1,t2,t3,t4; prepareRawNoCRC(t1,t2,t3,t4);
  bool ok40 = send40_7bit_expect0A();
  Serial.print(F("  0x40 ACK: ")); Serial.println(ok40 ? F("OK") : F("FAIL"));
  bool ok43 = false;
  if (ok40) {
    ok43 = send43_expect0A();
    Serial.print(F("  0x43 ACK: ")); Serial.println(ok43 ? F("OK") : F("FAIL"));
  }
  restoreRawRegs(t1,t2,t3,t4);
  return ok40 && ok43;
}

static void cmdMagicTestDetailed() {
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    Serial.println(F("ERR NoCard"));
    return;
  }
  // Для порядка завершим любые криптосессии
  rfid.PCD_StopCrypto1();

  Serial.println(F("OK MAGIC TEST BEGIN"));
  Serial.print(F("UID: ")); printHexArray(rfid.uid.uidByte, rfid.uid.size); Serial.println();

  bool res = false;
  // Вариант A
  if (!res) res = magicTryVariant_A();
  // Вариант B (некоторые клоны требуют второго 0x43)
  if (!res) res = magicTryVariant_B();
  // Вариант C (кому-то нужен «чистый» цикл)
  if (!res) res = magicTryVariant_C();

  if (res) {
    Serial.println(F("RESULT: POSSIBLE (Gen1A-like backdoor ACK detected)"));
  } else {
    Serial.println(F("RESULT: PROBABLY_NO (no backdoor ACKs detected)"));
  }

  // Завершим сессию
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  Serial.println(F("OK MAGIC TEST END"));
}


static MagicCheck tryMagicBackdoorCheck() {
  // 1) HALT (обычная команда: 0x50 0x00 + CRC_A)
  MFRC522::StatusCode status = rfid.PICC_HaltA();
  // Даже если статус не OK, продолжаем — некоторые карты уже в HALT или не отвечают строго по стандарту.

  // Сохраняем текущие регистры, чтобы потом восстановить
  uint8_t txModeReg   = rfid.PCD_ReadRegister(MFRC522::TxModeReg);
  uint8_t rxModeReg   = rfid.PCD_ReadRegister(MFRC522::RxModeReg);
  uint8_t bitFraming  = rfid.PCD_ReadRegister(MFRC522::BitFramingReg);
  uint8_t txControl   = rfid.PCD_ReadRegister(MFRC522::TxControlReg);

  // Включим антенну на всякий случай
  rfid.PCD_SetRegisterBitMask(MFRC522::TxControlReg, 0x03);

  // Отключаем CRC (Tx/Rx)
  rfid.PCD_ClearRegisterBitMask(MFRC522::TxModeReg, 0x80);
  rfid.PCD_ClearRegisterBitMask(MFRC522::RxModeReg, 0x80);

  // ---------- отправка 0x40 с 7 битами ----------
  {
    // Установим 7 бит для передачи (BitFramingReg[2:0] = 0b111 => 7)
    rfid.PCD_WriteRegister(MFRC522::BitFramingReg, (bitFraming & 0xF8) | 0x07);

    uint8_t cmd = 0x40;
    uint8_t resp[4];
    uint8_t respLen = sizeof(resp);
    // Вызов transceive: данные без CRC, 7-битная отправка настроена регистром
    status = rfid.PCD_TransceiveData(&cmd, 1, resp, &respLen, nullptr, 0, false);
    // В некоторых клон-картах ACK=0x0A; ответ может быть длиной 1 байт.
    if (status != MFRC522::STATUS_OK || respLen == 0 || resp[0] != 0x0A) {
      // Восстановление регистров и выход
      rfid.PCD_WriteRegister(MFRC522::TxModeReg, txModeReg);
      rfid.PCD_WriteRegister(MFRC522::RxModeReg, rxModeReg);
      rfid.PCD_WriteRegister(MFRC522::BitFramingReg, bitFraming);
      rfid.PCD_WriteRegister(MFRC522::TxControlReg, txControl);
      return MagicCheck::PROBABLY_NO;
    }
  }

  // ---------- отправка 0x43 (обычные 8 бит, CRC OFF) ----------
  {
    // Вернём обычную 8-битную передачу
    rfid.PCD_WriteRegister(MFRC522::BitFramingReg, (bitFraming & 0xF8) | 0x00);

    uint8_t cmd2 = 0x43;
    uint8_t resp2[4];
    uint8_t resp2Len = sizeof(resp2);
    status = rfid.PCD_TransceiveData(&cmd2, 1, resp2, &resp2Len, nullptr, 0, false);
    if (status != MFRC522::STATUS_OK || resp2Len == 0 || resp2[0] != 0x0A) {
      rfid.PCD_WriteRegister(MFRC522::TxModeReg, txModeReg);
      rfid.PCD_WriteRegister(MFRC522::RxModeReg, rxModeReg);
      rfid.PCD_WriteRegister(MFRC522::BitFramingReg, bitFraming);
      rfid.PCD_WriteRegister(MFRC522::TxControlReg, txControl);
      return MagicCheck::PROBABLY_NO;
    }
  }

  // Восстановим регистры
  rfid.PCD_WriteRegister(MFRC522::TxModeReg, txModeReg);
  rfid.PCD_WriteRegister(MFRC522::RxModeReg, rxModeReg);
  rfid.PCD_WriteRegister(MFRC522::BitFramingReg, bitFraming);
  rfid.PCD_WriteRegister(MFRC522::TxControlReg, txControl);

  return MagicCheck::POSSIBLE;
}

// Выполняет «мягкую проверку» только для MIFARE Classic (1K/4K/Mini)
static MagicCheck softCheckMagicUID(const MFRC522::Uid& uid, MFRC522::PICC_Type type) {
  (void)uid;
  if (type == MFRC522::PICC_TYPE_MIFARE_1K ||
      type == MFRC522::PICC_TYPE_MIFARE_4K ||
      type == MFRC522::PICC_TYPE_MIFARE_MINI) {
    return tryMagicBackdoorCheck();
  }
  return MagicCheck::PROBABLY_NO;
}

// ------------------ Идентификация метки ------------------

// ------------------ Имена типов PICC ------------------
// Возвращает читаемое название типа метки, сохраняя строку в памяти программы.
static const __FlashStringHelper* piccTypeToName(MFRC522::PICC_Type type) {
  switch (type) {
    case MFRC522::PICC_TYPE_MIFARE_MINI:     return F("MIFARE Mini");
    case MFRC522::PICC_TYPE_MIFARE_1K:       return F("MIFARE Classic 1K");
    case MFRC522::PICC_TYPE_MIFARE_4K:       return F("MIFARE Classic 4K");
    case MFRC522::PICC_TYPE_MIFARE_UL:       return F("MIFARE Ultralight");
    case MFRC522::PICC_TYPE_MIFARE_PLUS:     return F("MIFARE Plus");
    case MFRC522::PICC_TYPE_MIFARE_DESFIRE:  return F("MIFARE DESFire");
    case MFRC522::PICC_TYPE_TNP3XXX:         return F("MIFARE TNP3xxx");
    case MFRC522::PICC_TYPE_ISO_14443_4:     return F("ISO 14443-4");
    case MFRC522::PICC_TYPE_ISO_18092:       return F("FeliCa (ISO 18092)");
    case MFRC522::PICC_TYPE_NOT_COMPLETE:    return F("Not complete");
    default:                                 return F("Unknown");
  }
}

// I: краткая идентификация (без ATQA). Порядок и текст полей читает GUI.
static void cmdIdentify() {
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    Serial.println(F("ERR NoCard"));
    return;
  }

  // UID
  Serial.print(F("OK UID: "));
  printHexArray(rfid.uid.uidByte, rfid.uid.size);
  Serial.println();

  // SAK + Type
  Serial.print(F("SAK: "));
  printHexByte(rfid.uid.sak);
  Serial.println();

  MFRC522::PICC_Type type = rfid.PICC_GetType(rfid.uid.sak);
  Serial.print(F("Type: "));
  Serial.println(piccTypeToName(type));

  // Soft magic check (без записи)
  printMagicCheck(softCheckMagicUID(rfid.uid, type));

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();

  Serial.println(F("OK UID END"));  
}

// D: diagnostic — с ATQA и доп. расшифровкой
static void cmdDiagnostic() {
  // Сначала обычное обнаружение/чтение UID
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    Serial.println(F("ERR NoCard"));
    return;
  }

  Serial.println(F("OK DIAG"));
  Serial.print(F("UID: "));   printHexArray(rfid.uid.uidByte, rfid.uid.size); Serial.println();
  Serial.print(F("UID size: ")); Serial.println(rfid.uid.size);

  // ATQA: корректнее получать на "чистой" фазе.
  uint8_t atqa[2]; uint8_t atqaLen = sizeof(atqa);
  MFRC522::StatusCode st = rfid.PICC_WakeupA(atqa, &atqaLen);
  if (st == MFRC522::STATUS_OK && atqaLen == 2) {
    Serial.print(F("ATQA: ")); printHexArray(atqa, atqaLen); Serial.println();
  } else {
    Serial.println(F("ATQA: N/A"));
  }

  // SAK + Type
  Serial.print(F("SAK: ")); printHexByte(rfid.uid.sak); Serial.println();
  MFRC522::PICC_Type type = rfid.PICC_GetType(rfid.uid.sak);
  Serial.print(F("Type: ")); Serial.println(piccTypeToName(type));

  // Простая подсказка по SAK (bit7 всегда 0; младшие биты кодируют тип семейства)
  Serial.print(F("SAK bits: 0b"));
  for (int i = 7; i >= 0; --i) Serial.print((rfid.uid.sak >> i) & 1);
  Serial.println();

  // Soft magic check
  printMagicCheck(softCheckMagicUID(rfid.uid, type));

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();

  Serial.println(F("OK DIAG END"));  
}

// ------------------ Дополнительная диагностика меток ------------------
static void cmdMagicTestGen2() {
  // 0) Карта + UID
  if (!ensureCardAndUid()) return;

  // 1) Пробуем аутентификацию для блока 0 (обычно нужно по A, но встречается и по B)
  MFRC522::MIFARE_Key key;
  bool authed = false;

  // Попробуем Key A = FF.., потом Key B = FF.., потом Key A = 00.. (на твоей карте KeyA=00…)
  const byte KEY_FF[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
  const byte KEY_00[6] = {0,0,0,0,0,0};

  memcpy(key.keyByte, KEY_FF, 6);
  if (tryAuth(0, key, true)) authed = true;            // A=FF
  else {
    memcpy(key.keyByte, KEY_FF, 6);
    if (tryAuth(0, key, false)) authed = true;         // B=FF
    else {
      memcpy(key.keyByte, KEY_00, 6);
      if (tryAuth(0, key, true)) authed = true;        // A=00
    }
  }

  if (!authed) {
    Serial.println(F("ERR Auth Block0"));
    rfid.PICC_HaltA(); rfid.PCD_StopCrypto1();
    return;
  }

  // 2) Читаем Block 0
  byte buf[18]; byte len = sizeof(buf);
  MFRC522::StatusCode st = rfid.MIFARE_Read(0, buf, &len);
  if (st != MFRC522::STATUS_OK || len < 16) {
    Serial.println(F("ERR Read B0"));
    rfid.PICC_HaltA(); rfid.PCD_StopCrypto1();
    return;
  }

  // 3) Пытаемся «записать то же самое» обратно в B0 — на нормальной карте будет отказ.
  //    На Gen2 (UID-перезаписываемой) придёт OK.
  byte data16[16];
  memcpy(data16, buf, 16);

  st = rfid.MIFARE_Write(0, data16, 16);

  if (st == MFRC522::STATUS_OK) {
    Serial.println(F("RESULT: POSSIBLE_GEN2 (WRITE Block0 accepted for identical data)"));
  } else {
    Serial.print(F("RESULT: PROBABLY_NO (WRITE Block0 rejected) Code="));
    Serial.println((int)st);
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}

// Декодирует C-биты из байт [6..8] Trailer-блока.
// На выход: для блоков 0,1,2 и Trailer — триплеты C1,C2,C3 (0/1).
struct DataPerm {
  const char* r;
  const char* w;
  const char* inc;
  const char* dtr;
};
struct TrPerm {
  const char* KA_r;
  const char* KA_w;
  const char* AB_r;
  const char* AB_w;
  const char* KB_r;
  const char* KB_w;
  bool kbReadable;
};

static const DataPerm DATA_MAP[8] = {
/*000*/ {"A|B", "A|B", "A|B", "A|B"},
/*001*/ {"A|B", "—",   "—",   "A|B"},
/*010*/ {"A|B", "—",   "—",   "—"},
/*011*/ {"B",   "B",   "—",   "—"},
/*100*/ {"A|B", "B",   "—",   "—"},
/*101*/ {"B",   "—",   "—",   "—"},
/*110*/ {"A|B", "B",   "B",   "A|B"},
/*111*/ {"—",   "—",   "—",   "—"}
};

static const TrPerm TR_MAP[8] = {
/*000*/ {"Never","KeyA","KeyA","KeyA","KeyA","KeyA", true },
/*001*/ {"Never","KeyA","KeyA","KeyA","KeyA","KeyA", true }, // транспорт
/*010*/ {"Never","Never","KeyA","Never","KeyA","Never", true },
/*011*/ {"Never","KeyB","A|B","Never","KeyB","KeyB",  false},
/*100*/ {"Never","KeyB","A|B","Never","Never","KeyB", false},
/*101*/ {"Never","Never","A|B","Never","KeyB","Never", false},
/*110*/ {"Never","Never","A|B","Never","Never","Never",false},
/*111*/ {"Never","Never","A|B","Never","Never","Never",false}
};

// ------------------ Расшифровка прав доступа для вывода ------------------
struct AccessTriplet { uint8_t C1, C2, C3; };
struct AccessDecoded  { AccessTriplet blk[4]; bool inversionsOK; bool invertOK;};

// Возвращает значение одного бита: всегда 0 или 1.
static inline uint8_t getb(uint8_t v, uint8_t pos) {
  return (uint8_t)((v >> pos) & 0x01);
}

// Раскладывает три байта прав доступа на наборы C1/C2/C3 для вывода.
static AccessDecoded decodeAccessBits(const byte ab[3]) {
  AccessDecoded d{};
  uint8_t b6 = ab[0], b7 = ab[1], b8 = ab[2];

  // Вытаскиваем прямые биты по спецификации (порядок внутри тетрад: блоки 3..0)
  uint8_t C1_3 = getb(b7,7), C1_2 = getb(b7,6), C1_1 = getb(b7,5), C1_0 = getb(b7,4);
  uint8_t C3_3 = getb(b8,7), C3_2 = getb(b8,6), C3_1 = getb(b8,5), C3_0 = getb(b8,4);
  uint8_t C2_3 = getb(b8,3), C2_2 = getb(b8,2), C2_1 = getb(b8,1), C2_0 = getb(b8,0);

  // Проверяем инверсии
  bool invOK = true;
  invOK &= (getb(b6,7) == (uint8_t)!C2_3);
  invOK &= (getb(b6,6) == (uint8_t)!C2_2);
  invOK &= (getb(b6,5) == (uint8_t)!C2_1);
  invOK &= (getb(b6,4) == (uint8_t)!C2_0);

  invOK &= (getb(b6,3) == (uint8_t)!C1_3);
  invOK &= (getb(b6,2) == (uint8_t)!C1_2);
  invOK &= (getb(b6,1) == (uint8_t)!C1_1);
  invOK &= (getb(b6,0) == (uint8_t)!C1_0);

  invOK &= (getb(b7,3) == (uint8_t)!C3_3);
  invOK &= (getb(b7,2) == (uint8_t)!C3_2);
  invOK &= (getb(b7,1) == (uint8_t)!C3_1);
  invOK &= (getb(b7,0) == (uint8_t)!C3_0);

  // Заполняем по блокам 0..3
  d.blk[0].C1 = C1_0; d.blk[0].C2 = C2_0; d.blk[0].C3 = C3_0;
  d.blk[1].C1 = C1_1; d.blk[1].C2 = C2_1; d.blk[1].C3 = C3_1;
  d.blk[2].C1 = C1_2; d.blk[2].C2 = C2_2; d.blk[2].C3 = C3_2;
  d.blk[3].C1 = C1_3; d.blk[3].C2 = C2_3; d.blk[3].C3 = C3_3;

  d.inversionsOK = invOK;
  return d;
}

// Собирает C1/C2/C3 в индекс от 0 до 7 для таблицы прав доступа.
static uint8_t packC(const AccessTriplet& t) {
  return (uint8_t)( (t.C1<<2) | (t.C2<<1) | (t.C3) ); // C1C2C3 как двоичное число
}

// Печатает одну строку с правами доступа для блока данных.
static void printDataPermLine(uint8_t blkIdx, const DataPerm& p) {
  Serial.print(F("  B")); Serial.print(blkIdx);
  Serial.print(F(": R="));  Serial.print(p.r);
  Serial.print(F(" W="));   Serial.print(p.w);
  Serial.print(F(" Val[INC=")); Serial.print(p.inc);
  Serial.print(F(" D/T/R="));   Serial.print(p.dtr);
  Serial.println(F("]"));
}

// Печатает описание прав доступа для служебного блока сектора.
static void printTrailerPermLine(const TrPerm& t) {
  Serial.print(F("  TR: KeyA[r=")); Serial.print(t.KA_r); Serial.print(F(" w=")); Serial.print(t.KA_w); Serial.println(F("]"));
  Serial.print(F("      AB  [r=")); Serial.print(t.AB_r); Serial.print(F(" w=")); Serial.print(t.AB_w); Serial.println(F("]"));
  Serial.print(F("      KeyB[r=")); Serial.print(t.KB_r); Serial.print(F(" w=")); Serial.print(t.KB_w); Serial.print(F("]"));
  if (t.kbReadable) Serial.print(F("  (KeyB READABLE → not usable for AUTH)"));
  Serial.println();
}


// Выводит уже декодированные тройки битов и их текстовую расшифровку.
static void printAccessTriplets(const AccessDecoded& d) {
  Serial.print(F("Perms C-bits: "));
  for (int i=0;i<4;i++) {
    if (i<3) { Serial.print(F("B")); Serial.print(i); }
    else     { Serial.print(F("TR3")); }
    Serial.print('=');
    Serial.print(d.blk[i].C1);
    Serial.print(d.blk[i].C2);
    Serial.print(d.blk[i].C3);
    if (i!=3) Serial.print(' ');
  }
  Serial.print(F("  [INV=")); Serial.print(d.inversionsOK ? F("OK") : F("BAD")); Serial.println(']');
}




static void cmdReadFullDump() {
  if (!ensureCardAndUid()) return;

  Serial.println(F("OK DUMP BEGIN"));

  for (uint8_t sec = 0; sec < 16; ++sec) {
    const char* keyname = "?";
    bool usedA = true;

    if (!authSectorAny(sec, keyname, usedA)) {
      Serial.print(F("[Sector ")); if (sec<10) Serial.print('0'); Serial.print(sec);
      Serial.println(F("] ERR Auth"));
      // Идём дальше к следующему сектору
      continue;
    }

    Serial.print(F("[Sector ")); if (sec<10) Serial.print('0'); Serial.print(sec); Serial.print(F("] "));
    Serial.print(F("Auth: ")); Serial.print(usedA ? F("KeyA ") : F("KeyB "));
    Serial.print(keyname);
    Serial.println();

    uint8_t firstBlk = sectorFirstBlock(sec);
    byte data[18];

    // Читаем 4 блока
    for (uint8_t i=0; i<4; ++i) {
      uint8_t blk = firstBlk + i;
      byte len = sizeof(data);
      MFRC522::StatusCode st = rfid.MIFARE_Read(blk, data, &len);
      Serial.print(F("Blk "));
      if (blk < 10) { Serial.print('0'); } 
      Serial.print(blk); 
      Serial.print(F(": "));
      if (st == MFRC522::STATUS_OK && len >= 16) {
        for (int j=0;j<16;j++) {
          if (data[j] < 0x10) Serial.print('0');
          Serial.print(data[j], HEX);
          if (j!=15) Serial.print(' ');
        }
        Serial.println();

        // Если это Trailer-блок — распечатаем C-биты
        if (i == 3) {
          const byte* access = &data[6]; // bytes 6..8
          AccessDecoded d = decodeAccessBits(access);
          printAccessTriplets(d);
        }

      } else {
        Serial.println(F("ERR Read"));
      }
    }
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();

  Serial.println(F("OK DUMP END"));
}

static void cmdPrintPermsAll() {
  if (!ensureCardAndUid()) return;

  Serial.println(F("OK PERMS BEGIN"));
  for (uint8_t sec = 0; sec < 16; ++sec) {
    const char* keyname = "?";
    bool usedA = true;
    if (!authSectorAny(sec, keyname, usedA)) {
      Serial.print(F("[Sector ")); if (sec<10) Serial.print('0'); Serial.print(sec);
      Serial.println(F("] ERR Auth"));
      continue;
    }

    uint8_t trBlk = sectorFirstBlock(sec) + 3;
    byte data[18]; byte len = sizeof(data);
    MFRC522::StatusCode st = rfid.MIFARE_Read(trBlk, data, &len);
    Serial.print(F("[Sector ")); if (sec<10) Serial.print('0'); Serial.print(sec); Serial.print(F("] "));
    if (st == MFRC522::STATUS_OK && len >= 16) {
      const byte* access = &data[6];
      AccessDecoded d = decodeAccessBits(access);
      printAccessTriplets(d);
    } else {
      Serial.println(F("ERR Read Trailer"));
    }
  }
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  Serial.println(F("OK PERMS END"));
}

static void cmdReadFullDump2() {
  if (!ensureCardAndUid()) return;
  Serial.println(F("OK DUMP2 BEGIN"));

  for (uint8_t sec = 0; sec < 16; ++sec) {
    const char* keyname = "?"; bool usedA = true;
    if (!authSectorAny(sec, keyname, usedA)) {
      Serial.print(F("[Sector ")); if (sec<10) Serial.print('0'); Serial.print(sec);
      Serial.println(F("] ERR Auth"));
      continue;
    }

    Serial.print(F("[Sector ")); if (sec<10) Serial.print('0'); Serial.print(sec); Serial.print(F("] "));
    Serial.print(F("Auth: ")); Serial.print(usedA ? F("KeyA ") : F("KeyB ")); Serial.println(keyname);

    uint8_t base = sectorFirstBlock(sec);
    byte blk[18]; byte len;

    // Читаем 3 data-блока
    for (uint8_t i=0;i<3;i++) {
      len = sizeof(blk);
      MFRC522::StatusCode st = rfid.MIFARE_Read(base+i, blk, &len);
      Serial.print(F("Blk ")); if (base+i<10) Serial.print('0'); Serial.print(base+i); Serial.print(F(": "));
      if (st == MFRC522::STATUS_OK && len >= 16) {
        for (int j=0;j<16;j++){ if (blk[j]<0x10) Serial.print('0'); Serial.print(blk[j],HEX); if(j!=15) Serial.print(' ');}
        Serial.println();
      } else {
        Serial.println(F("ERR Read"));
      }
    }

    // Читаем trailer
    len = sizeof(blk);
    MFRC522::StatusCode st = rfid.MIFARE_Read(base+3, blk, &len);
    Serial.print(F("Blk ")); if (base+3<10) Serial.print('0'); Serial.print(base+3); Serial.print(F(": "));
    if (st == MFRC522::STATUS_OK && len >= 16) {
      for (int j=0;j<16;j++){ if (blk[j]<0x10) Serial.print('0'); Serial.print(blk[j],HEX); if(j!=15) Serial.print(' ');}
      Serial.println();

      // Расшифровка прав
      const byte* ab = &blk[6];
      AccessDecoded d = decodeAccessBits(ab);
      Serial.print(F("C-bits: ")); // контролька
      printAccessTriplets(d);

      // Data blocks
      for (uint8_t i=0;i<3;i++) {
        uint8_t idx = packC(d.blk[i]);
        printDataPermLine(i, DATA_MAP[idx]);
      }
      // Trailer
      uint8_t tIdx = packC(d.blk[3]);
      printTrailerPermLine(TR_MAP[tIdx]);

    } else {
      Serial.println(F("ERR Read Trailer"));
    }
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  Serial.println(F("OK DUMP2 END"));
}


static void cmdPrintPermsAll2() {
  if (!ensureCardAndUid()) return;
  Serial.println(F("OK PERMS2 BEGIN"));

  for (uint8_t sec=0; sec<16; ++sec) {
    const char* keyname="?"; bool usedA=true;
    if (!authSectorAny(sec, keyname, usedA)) {
      Serial.print(F("[Sector ")); if (sec<10) Serial.print('0'); Serial.print(sec);
      Serial.println(F("] ERR Auth"));
      continue;
    }
    uint8_t tr = sectorFirstBlock(sec)+3;
    byte blk[18]; byte len=sizeof(blk);
    MFRC522::StatusCode st = rfid.MIFARE_Read(tr, blk, &len);
    Serial.print(F("[Sector ")); if (sec<10) Serial.print('0'); Serial.print(sec); Serial.println(F("]"));
    if (st == MFRC522::STATUS_OK && len>=16) {
      AccessDecoded d = decodeAccessBits(&blk[6]);
      // Data
      for (uint8_t i=0;i<3;i++) {
        uint8_t idx = packC(d.blk[i]);
        Serial.print(F("  B")); Serial.print(i); Serial.print(F(": R="));
        Serial.print(DATA_MAP[idx].r); Serial.print(F(" W=")); Serial.print(DATA_MAP[idx].w);
        Serial.print(F(" Val[INC=")); Serial.print(DATA_MAP[idx].inc);
        Serial.print(F(" D/T/R="));  Serial.print(DATA_MAP[idx].dtr); Serial.println(F("]"));
      }
      // Trailer
      uint8_t tIdx = packC(d.blk[3]);
      printTrailerPermLine(TR_MAP[tIdx]);
    } else {
      Serial.println(F("  ERR Read Trailer"));
    }
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  Serial.println(F("OK PERMS2 END"));
}

// parse helpers
// Преобразует один HEX-символ в число; для недопустимого символа возвращает -1.
static int hexNib(char c){
  if(c>='0'&&c<='9') return c-'0';
  if(c>='A'&&c<='F') return 10+(c-'A');
  if(c>='a'&&c<='f') return 10+(c-'a');
  return -1;
}
static bool parseHex12ToKey(const String& s, byte out[6]) {
  if (s.length()!=12) return false;
  for(int i=0;i<6;i++){
    int hi=hexNib(s[2*i]); int lo=hexNib(s[2*i+1]);
    if(hi<0||lo<0) return false;
    out[i]=(byte)((hi<<4)|lo);
  }
  return true;
}

static bool parseHex32To16(const String& s, byte out[16]) {
  if (s.length()!=32) return false;
  auto hn=[](char c)->int{
    if(c>='0'&&c<='9') return c-'0';
    if(c>='A'&&c<='F') return 10+(c-'A');
    if(c>='a'&&c<='f') return 10+(c-'a');
    return -1;
  };
  for (int i=0;i<16;i++) {
    int hi=hn(s[2*i]); int lo=hn(s[2*i+1]);
    if (hi<0||lo<0) return false;
    out[i]=(byte)((hi<<4)|lo);
  }
  return true;
}


// ------------------ Обработчики настроек аутентификации ------------------
static void cmdKeysShow() {
  Serial.println(F("OK KEYS"));
  for (int s=0;s<8;s++){
    Serial.print(F("Slot ")); Serial.print(s); Serial.print(F(": "));
    printKey6(KEY_SLOTS[s].key);
    Serial.print(F("  [")); Serial.print(KEY_SLOTS[s].name); Serial.println(F("]"));
  }
  Serial.println(F("OK KEYS END"));  
}

static void cmdKeyFill() {
  // ожидаем "KF <idx> <HEX12> [name]"
  String idxS = nextToken(); if (idxS.length()==0){ Serial.println(F("ERR KF idx")); return; }
  int idx = idxS.toInt();
  if (idx<0 || idx>7){ Serial.println(F("ERR KF idxRange")); return; }
  String hex = nextToken(); if (hex.length()==0){ Serial.println(F("ERR KF hex")); return; }
  byte k[6];
  if (!parseHex12ToKey(hex, k)){ Serial.println(F("ERR KF hexFmt")); return; }
  memcpy(KEY_SLOTS[idx].key, k, 6);
  // необязательная метка
  String nm = restOfLine(); nm.trim();
  if (nm.length()>0) {
    nm.toCharArray(KEY_SLOTS[idx].name, sizeof(KEY_SLOTS[idx].name));
    KEY_SLOTS[idx].name[sizeof(KEY_SLOTS[idx].name)-1]='\0';
  } else {
    // авто-метка по первым байтам
    snprintf(KEY_SLOTS[idx].name, sizeof(KEY_SLOTS[idx].name), "%02X%02X..", k[0], k[1]);
  }
  Serial.print(F("OK KF ")); Serial.print(idx); Serial.print(F(": "));
  printKey6(KEY_SLOTS[idx].key);
  Serial.print(F(" [")); Serial.print(KEY_SLOTS[idx].name); Serial.println(F("]"));
}

static void cmdKeysClear() {
  keysResetDefaults();
  Serial.println(F("OK KCLR"));
}

// Преобразование номера блока -> номер сектора
// Определяет сектор по абсолютному номеру блока с учётом размера секторов Classic.
static uint8_t blockToSector(uint16_t blk) {
  MFRC522::PICC_Type t = rfid.PICC_GetType(rfid.uid.sak);

  // MIFARE Mini/1K: 16 секторов по 4 блока
  if (t == MFRC522::PICC_TYPE_MIFARE_MINI || t == MFRC522::PICC_TYPE_MIFARE_1K) {
    return (uint8_t)(blk / 4);
  }

  // MIFARE 4K: секторы 0..31 по 4 блока, 32..39 по 16 блоков
  if (t == MFRC522::PICC_TYPE_MIFARE_4K) {
    if (blk < 128) return (uint8_t)(blk / 4);                  // 0..31
    else           return (uint8_t)(32 + (blk - 128) / 16);    // 32..39
  }

  // По умолчанию считаем как у 1K
  return (uint8_t)(blk / 4);
}


static void cmdWriteBlock() {
  // ожидаем: WB <blk> <32HEX>
  String sBlk = nextToken();
  String sHex = nextToken();
  if (sBlk.length()==0 || sHex.length()==0) { Serial.println(F("ERR WB args")); return; }

  int blk = sBlk.toInt();
  if (blk < 0 || blk > 63) { Serial.println(F("ERR WB blkRange")); return; }

  // запрет писать трейлеры этой командой
  if ((blk % 4) == 3) { Serial.println(F("ERR WB trailerUseWT")); return; }

  if (!ensureCardAndUid()) return;

  const char* usedKeyName="?"; bool usedA=true; int usedSlot=-1;
  if (!authBlockAny((uint8_t)blk, usedKeyName, usedA, &usedSlot)) { Serial.println(F("ERR Auth")); return; }

  // читаем трейлер сектора -> разберём права
  uint8_t sec = blockToSector((uint8_t)blk);
  uint8_t trBlk = sectorFirstBlock(sec) + 3;

  byte tr[18]; byte len=sizeof(tr);
  MFRC522::StatusCode st = rfid.MIFARE_Read(trBlk, tr, &len);
  if (st != MFRC522::STATUS_OK || len < 16) { Serial.println(F("ERR ReadTrailer")); return; }

  AccessDecoded d = decodeAccessBits(&tr[6]);
  uint8_t di = blk % 4;            // 0..3
  uint8_t mapIdx = packC(d.blk[di]); // C1C2C3 -> 0..7

  // проверка права на запись
  const char* wperm = DATA_MAP[mapIdx].w; // "A|B", "B", "—"
  bool allowed = false;
  if (wperm[0]=='A' && wperm[1]=='|' && wperm[2]=='B') allowed = true;
  else if (wperm[0]=='B' && wperm[1]=='\0')            allowed = (!usedA); // только если аутентификация KeyB
  else allowed = false;

  if (!allowed) {
    Serial.print(F("ERR Forbidden (W=")); Serial.print(wperm);
    Serial.print(F(", auth=")); Serial.print(usedA?F("A"):F("B"));
    Serial.println(F(")"));
    return;
  }

  // парсим данные
  byte data[16];
  if (!parseHex32To16(sHex, data)) { Serial.println(F("ERR WB hexFmt")); return; }

  // запись
  st = rfid.MIFARE_Write((uint8_t)blk, data, 16);
  if (st != MFRC522::STATUS_OK) {
    Serial.print(F("ERR Write: ")); Serial.println((int)st);
  } else {
    Serial.print(F("OK WB ")); if (blk<10) Serial.print('0'); Serial.print(blk);
    Serial.print(F(" via ")); Serial.print(usedA?F("KeyA "):F("KeyB "));
    Serial.print(usedKeyName); Serial.println();
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}

static void cmdKLoad() {
  String what = nextToken(); what.toUpperCase();
  if (what == "COMMON") {
    keysLoadCommon();
    Serial.println(F("OK KLOAD COMMON"));
  } else {
    Serial.println(F("ERR KLOAD arg"));
  }
}

// static bool ensureSelected(int retries=3) {
//   for (int i=0;i<retries;i++) {
//     if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) return true;
//     delay(5);
//   }
//   return false;
// }

static bool ensureSelectedOnce(int retries=3){
  for(int i=0;i<retries;i++){
    if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) return true;
    delay(5);
  }
  return false;
}

// попытка: AUTH (A/B) + READ того же блока -> успех?
static bool tryAuthReadTrailer(uint8_t trBlk, bool useA, int &slotOut, const char* &nameOut){
  MFRC522::MIFARE_Key key;
  byte buf[18]; byte len=sizeof(buf);
  for (int s=0; s<8; ++s) {
    memcpy(key.keyByte, KEY_SLOTS[s].key, 6);
    auto st = rfid.PCD_Authenticate(useA ? MFRC522::PICC_CMD_MF_AUTH_KEY_A
                                         : MFRC522::PICC_CMD_MF_AUTH_KEY_B,
                                    trBlk, &key, &(rfid.uid));
    if (st == MFRC522::STATUS_OK) {
      // подтверждаем чтением трейлера
      st = rfid.MIFARE_Read(trBlk, buf, &len);
      rfid.PCD_StopCrypto1();
      if (st == MFRC522::STATUS_OK && len>=16) {
        slotOut = s; nameOut = KEY_SLOTS[s].name; return true;
      }
    } else {
      rfid.PCD_StopCrypto1();
    }
  }
  return false;
}

// ------------------ Специализированная проверка аутентификации ------------------
static void cmdKScan() {
  if (!ensureSelectedOnce()) { Serial.println(F("ERR NoCard")); return; }

  Serial.println(F("OK KSCAN BEGIN"));
  for (uint8_t sec=0; sec<16; ++sec) {
    rfid.PCD_StopCrypto1(); // на всякий

    uint8_t trBlk = sectorFirstBlock(sec) + 3;  // ТЕСТИРУЕМ ТРЕЙЛЕР
    int slotA=-1, slotB=-1; const char* nameA=nullptr; const char* nameB=nullptr;

    bool okA = tryAuthReadTrailer(trBlk, /*useA=*/true,  slotA, nameA);
    bool okB = tryAuthReadTrailer(trBlk, /*useA=*/false, slotB, nameB);

    Serial.print(F("SEC ")); if (sec<10) Serial.print('0'); Serial.print(sec); Serial.print(F(": "));
    Serial.print(F("A=")); if (okA){ Serial.print(F("slot")); Serial.print(slotA); Serial.print('/'); Serial.print(nameA); } else Serial.print(F("--"));
    Serial.print(F("  B=")); if (okB){ Serial.print(F("slot")); Serial.print(slotB); Serial.print('/'); Serial.print(nameB); } else Serial.print(F("--"));
    Serial.println();
  }
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  Serial.println(F("OK KSCAN END"));
}






// ------------------ Изменение служебных данных метки ------------------
static void cmdWriteTrailer() {
  // WT <sec> <KA|-> <AB|-> <GP|-> <KB|->
  String sSec = nextToken();
  String sKA  = nextToken();
  String sAB  = nextToken();
  String sGP  = nextToken();
  String sKB  = nextToken();
  if (sSec.length()==0||sKA.length()==0||sAB.length()==0||sGP.length()==0||sKB.length()==0) { Serial.println(F("ERR WT args")); return; }

  int sec = sSec.toInt();
  if (sec<0 || sec>15) { Serial.println(F("ERR WT secRange")); return; }

  if (!ensureCardAndUid()) return;

  uint8_t trBlk = sectorFirstBlock((uint8_t)sec) + 3;

  // 1) auth трейлера любым ключом из слотов (с автоподгрузкой common)
  const char* usedKeyName="?"; bool usedA=true; int usedSlot=-1;
  if (!authBlockAny(trBlk, usedKeyName, usedA, &usedSlot)) { Serial.println(F("ERR Auth")); return; }

  // 2) читаем текущий трейлер
  byte tr[18]; byte len=sizeof(tr);
  MFRC522::StatusCode st = rfid.MIFARE_Read(trBlk, tr, &len);
  if (st!=MFRC522::STATUS_OK || len<16) { Serial.println(F("ERR ReadTrailer")); rfidCleanup(); return; }

  // 3) разбор текущих прав и проверка инвертов Access Bits
  AccessDecoded cur = decodeAccessBits(&tr[6]);
  if (!cur.invertOK)  Serial.println(F("WARN AB_INV (current)"));
  uint8_t tIdx = packC(cur.blk[3]); // TR triplet index

  // 4) собрать будущий трейлер в буфер newTr
  byte newTr[16]; memcpy(newTr, tr, 16);

  // KA
  if (sKA != "-") {
    byte ka[6]; if (!parseHexN(sKA, ka, 6)) { Serial.println(F("ERR KA hex")); rfidCleanup(); return; }
    // Проверка права записи KA по TR_MAP
    const char* need = TR_MAP[tIdx].KA_w; // "KeyA"/"KeyB"/"Never"
    bool ok = (need[0]=='K' && ((need[3]=='A' && usedA) || (need[3]=='B' && !usedA)));
    if (!ok) { Serial.println(F("ERR KA Forbidden")); rfidCleanup(); return; }
    memcpy(&newTr[0], ka, 6);
  }

  // AB (байты 6..8) — принимаем как «сырые 3 байта» с инвертами
  if (sAB != "-") {
    byte ab[3]; if (!parseHexN(sAB, ab, 3)) { Serial.println(F("ERR AB hex")); rfidCleanup(); return; }
    memcpy(&newTr[6], ab, 3);
    // проверим валидность инверт-битов
    AccessDecoded test = decodeAccessBits(&newTr[6]);
    if (!test.invertOK) { Serial.println(F("ERR AB_INV (new)")); rfidCleanup(); return; }
  }

  // GPB (байт 9)
  if (sGP != "-") {
    byte gp[1]; if (!parseHexN(sGP, gp, 1)) { Serial.println(F("ERR GP hex")); rfidCleanup(); return; }
    newTr[9] = gp[0];
  }

  // KB (10..15)
  if (sKB != "-") {
    byte kb[6]; if (!parseHexN(sKB, kb, 6)) { Serial.println(F("ERR KB hex")); rfidCleanup(); return; }
    // Проверка права записи KB
    const char* need = TR_MAP[tIdx].KB_w; // "KeyA"/"KeyB"/"Never"
    bool ok = (need[0]=='K' && ((need[3]=='A' && usedA) || (need[3]=='B' && !usedA)));
    if (!ok) { Serial.println(F("ERR KB Forbidden")); rfidCleanup(); return; }
    memcpy(&newTr[10], kb, 6);
  }

  // 5) Дополнительная защита от «самоблокировки»:
  //    - запрещаем устанавливать такие C-биты, при которых KeyB становится читаемым И одновременно менять KA на неизвестный нам ключ
  //      (иначе можно потерять auth, т.к. KeyB-readable => им аутентифицироваться нельзя)
  {
    AccessDecoded after = decodeAccessBits(&newTr[6]);
    uint8_t afterIdx = packC(after.blk[3]);
    bool kbReadable = TR_MAP[afterIdx].kbReadable; // если true — KeyB читаем, значит для auth не годится
    bool kaChanged = (memcmp(&newTr[0], tr, 6) != 0);
    if (kbReadable && kaChanged && usedA) {
      Serial.println(F("ERR SAFE: KeyB readable + KA changed (risk lock)"));
      rfidCleanup();
      return;
    }
  }

  // 6) Записываем трейлер
  st = rfid.MIFARE_Write(trBlk, newTr, 16);
  if (st != MFRC522::STATUS_OK) {
    Serial.print(F("ERR Write: ")); Serial.println((int)st);
    rfidCleanup(); return;
  }

  Serial.print(F("OK WT sec ")); Serial.print(sec);
  Serial.print(F(" via ")); Serial.print(usedA?F("KeyA "):F("KeyB ")); Serial.println(usedKeyName);

  // 7) если ключи поменялись — предложим обновить слот(ы)
  if (sKA != "-") {
    Serial.println(F("NOTE: KeyA changed. Use KF <slot> <KAhex> to update your slots."));
  }
  if (sKB != "-") {
    Serial.println(F("NOTE: KeyB changed. Use KF <slot> <KBhex> to update your slots."));
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}

// ------------------ Изменение идентификатора метки ------------------
static void cmdWriteUID() {
  String s = nextToken();
  if (s.length()!=8) { Serial.println(F("ERR WUID args")); return; }

  uint8_t newUID[4];
  if (!parseHexN(s, newUID, 4)) { Serial.println(F("ERR WUID hex")); return; }
  uint8_t bcc = uidBCC(newUID);

  // режим по умолчанию
  enum ManufMode {KEEP_CUR, SET_MANUF, ZERO_MANUF};
  ManufMode mm = KEEP_CUR;
  uint8_t manufExplicit[11];

  // читаем необязательные параметры
  String opt = nextToken();
  if (opt.length()) {
    opt.toUpperCase();
    if (opt == "KEEP") {
      mm = KEEP_CUR;
    } else if (opt == "ZERO") {
      mm = ZERO_MANUF;
    } else if (opt == "MANUF") {
      String mstr = nextToken();
      if (mstr.length()!=22 || !parseHexN(mstr, manufExplicit, 11)) {
        Serial.println(F("ERR MANUF hex(22)"));
        return;
      }
      mm = SET_MANUF;
    } else {
      Serial.println(F("ERR WUID opt"));
      return;
    }
  }

  if (!ensureCardAndUid()) return;

  byte b0[18]; byte len=sizeof(b0);
  bool haveB0=false;

  // --- Путь Gen2: AUTH+READ+WRITE блока 0
  {
    const char* usedName=nullptr; bool usedA=true; int slot=-1;
    if (authBlockAny(0, usedName, usedA, &slot)) {
      MFRC522::StatusCode st = rfid.MIFARE_Read(0, b0, &len);
      if (st==MFRC522::STATUS_OK && len>=16) haveB0 = true;

      uint8_t out[16];
      if (haveB0) memcpy(out, b0, 16); else memset(out, 0x00, 16);
      out[0]=newUID[0]; out[1]=newUID[1]; out[2]=newUID[2]; out[3]=newUID[3]; out[4]=bcc;

      // применяем выбранный режим мануфа
      if      (mm==KEEP_CUR) { if (!haveB0) { rfidCleanup(); Serial.println(F("ERR NEED_MANUF")); return; } /* уже скопировано */ }
      else if (mm==SET_MANUF){ memcpy(&out[5], manufExplicit, 11); }
      else /*ZERO*/          { memset(&out[5], 0x00, 11); }

      st = rfid.MIFARE_Write(0, out, 16);
      rfidCleanup();
      if (st==MFRC522::STATUS_OK) {
        Serial.print(F("OK WUID Gen2 via ")); Serial.print(usedA?F("KeyA "):F("KeyB "));
        Serial.println(usedName?usedName:"?");
        return;
      }
    }
    rfidCleanup();
  }

  // --- Путь Gen1A (magic backdoor) ---
  // Вход в backdoor: HLTA -> 0x40(7бит) -> 0x43
  rfid.PICC_HaltA(); delay(1);
  MFRC522::StatusCode st;
  byte cmd40=0x40, validBits=7;
  st = rfid.PCD_TransceiveData(&cmd40, 1, nullptr, nullptr, &validBits);
  if (st != MFRC522::STATUS_OK) { rfidCleanup(); Serial.println(F("ERR Gen1A 0x40")); return; }
  byte cmd43=0x43;
  st = rfid.PCD_TransceiveData(&cmd43, 1, nullptr, nullptr);
  if (st != MFRC522::STATUS_OK) { rfidCleanup(); Serial.println(F("ERR Gen1A 0x43")); return; }

  // В backdoor пробуем прочитать Block0, чтобы KEEP был честным
  len=sizeof(b0); haveB0=false;
  st = rfid.MIFARE_Read(0, b0, &len);
  if (st==MFRC522::STATUS_OK && len>=16) haveB0=true;

  uint8_t out[16];
  if (haveB0) memcpy(out, b0, 16); else memset(out, 0x00, 16);
  out[0]=newUID[0]; out[1]=newUID[1]; out[2]=newUID[2]; out[3]=newUID[3]; out[4]=bcc;

  if      (mm==KEEP_CUR) { if (!haveB0) { rfidCleanup(); Serial.println(F("ERR NEED_MANUF")); return; } }
  else if (mm==SET_MANUF){ memcpy(&out[5], manufExplicit, 11); }
  else /*ZERO*/          { memset(&out[5], 0x00, 11); }

  st = rfid.MIFARE_Write(0, out, 16);
  rfidCleanup();
  if (st==MFRC522::STATUS_OK) Serial.println(F("OK WUID Gen1A"));
  else                        Serial.println(F("ERR WUID write"));
}

// Обрабатывает запрос на восстановление связи с меткой и сообщает статус по Serial.
static void cmdRecover() {
  bool ok = recoverAndReselect();
  if (ok) {
    Serial.print(F("OK RECOVER UID: "));
    for (byte i=0;i<rfid.uid.size;i++){
      if (rfid.uid.uidByte[i]<16) Serial.print('0');
      Serial.print(rfid.uid.uidByte[i], HEX);
      if (i!=rfid.uid.size-1) Serial.print(' ');
    }
    Serial.println();
  } else {
    Serial.println(F("ERR NoCard"));
  }
}







// ------------------ Диспетчер команд Serial ------------------
// processLine получает одну готовую строку. Ответы составляют протокол с GUI.
static void processLine(const String& line) {
  String cmd = line; cmd.trim();
  if (!cmd.length()) return;
  if (isSpaceCh(line[0])) {
    // Не выполняем команду, если её начало неоднозначно.
    Serial.println(F("ERR Arg"));
    return;
  }

  // Разбираем имя и аргументы один раз, из одной строки.
  const int sp = cmd.indexOf(' ');
  String op = sp < 0 ? cmd : cmd.substring(0, sp);
  String args = sp < 0 ? String("") : cmd.substring(sp + 1);
  op.toUpperCase();
  args.trim();
  setArgLine(args);

  if (op == "I") {
    cmdIdentify();
  } else if (op == "D") {
    cmdDiagnostic();
  } else if (op == "M") {
    cmdMagicTestDetailed();
  } else if (op == "RB") {
    cmdReadBlock(args);
  } else if (op == "RS") {
    cmdReadSector(args);
  } else if (op == "M2") {
    cmdMagicTestGen2();
  } else if (op == "R") {
    cmdReadFullDump();
  } else if (op == "R2") {
    cmdReadFullDump2();
  } else if (op == "P") {
    cmdPrintPermsAll();
  } else if (op == "P2") {
    cmdPrintPermsAll2();
  } else if (op == "KS") {
    cmdKeysShow();
  } else if (op == "KF") {
    cmdKeyFill();
  } else if (op == "KCLR") {
    cmdKeysClear();
  } else if (op == "WB") {
   cmdWriteBlock();
  } else if (op == "KLOAD") { 
    cmdKLoad(); 
  } else if (op == "KSCAN") { 
    cmdKScan(); 
  } else if (op == "WT") { 
    cmdWriteTrailer(); 
  } else if (op == "WUID") { 
    cmdWriteUID(); 
  } else if (op == "RECOVER") { 
    cmdRecover(); 
  } else if (op.length() == 0) {
    // ignore
  } else {
    Serial.println(F("ERR UnknownCmd"));
  }
}
