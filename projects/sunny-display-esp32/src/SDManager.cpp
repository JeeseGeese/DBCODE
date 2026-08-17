#include "SDManager.h"

#include <Arduino.h>
#include <FS.h>
#include <SD.h>
#include <SPI.h>

#include "Config.h"

namespace {
SPIClass sdSpi(VSPI);  // hardware VSPI -- freed by the LGFXDevice.h reallocation
bool sdReady = false;
uint32_t mountedFrequencyHz = 0;

const char *cardTypeName(uint8_t type) {
  switch (type) {
    case CARD_MMC: return "MMC";
    case CARD_SD: return "SDSC";
    case CARD_SDHC: return "SDHC";
    case CARD_NONE: return "NONE";
    default: return "UNKNOWN";
  }
}
}  // namespace

bool initSDManager() {
  Serial.println(F("[SD] init (hardware VSPI: SCLK=18 MISO=19 MOSI=23 CS=5)"));
  sdSpi.begin(SD_PIN_SCLK, SD_PIN_MISO, SD_PIN_MOSI, SD_PIN_CS);

  // V1.2.4 performance experiment (user-approved, reversible): try 25MHz
  // first for SD-backed animation bandwidth; the validated 10MHz and 4MHz
  // remain as automatic fallbacks if the faster rate fails to mount.
  const uint32_t tryFrequencies[] = {25000000, 10000000, 4000000};
  for (uint32_t freq : tryFrequencies) {
    if (SD.begin(SD_PIN_CS, sdSpi, freq)) {
      sdReady = true;
      mountedFrequencyHz = freq;
      break;
    }
    SD.end();
  }

  if (!sdReady) {
    Serial.println(F("[SD] mount FAIL (tried 10MHz, 4MHz) -- card missing, unformatted, or bus conflict"));
    return false;
  }

  uint64_t sizeMB = SD.cardSize() / (1024ULL * 1024ULL);
  uint64_t totalMB = SD.totalBytes() / (1024ULL * 1024ULL);
  uint64_t usedMB = SD.usedBytes() / (1024ULL * 1024ULL);
  Serial.printf("[SD] mount PASS at %lu Hz\n", (unsigned long)mountedFrequencyHz);
  Serial.printf("[SD] type=%s card=%lluMB\n", cardTypeName(SD.cardType()), (unsigned long long)sizeMB);
  Serial.printf("[SD] filesystem total=%lluMB used=%lluMB free=%lluMB\n", (unsigned long long)totalMB,
                (unsigned long long)usedMB, (unsigned long long)(totalMB - usedMB));
  return true;
}

bool isSDReady() { return sdReady; }

void runSDValidation() {
  if (!sdReady) return;
  static const char *kTestPath = "/sunny_test/hello.txt";
  static const char *kTestContent = "Sunny SD test OK";

  // --- hello.txt round-trip (write skipped once a prior boot verified) ---
  bool needWrite = true;
  {
    File existing = SD.open(kTestPath, FILE_READ);
    if (existing) {
      String content = existing.readString();
      existing.close();
      if (content == kTestContent) {
        needWrite = false;
        Serial.println(F("[SD] hello.txt already validated on a previous boot (skipping rewrite)"));
        Serial.println(F("[SD] READ PASS"));
      }
    }
  }
  if (needWrite) {
    if (!SD.exists("/sunny_test")) SD.mkdir("/sunny_test");
    File out = SD.open(kTestPath, FILE_WRITE);
    if (!out) {
      Serial.println(F("[SD] WRITE FAIL (could not open /sunny_test/hello.txt for writing)"));
      return;
    }
    out.print(kTestContent);
    out.close();
    Serial.println(F("[SD] WRITE PASS"));

    File in = SD.open(kTestPath, FILE_READ);
    if (!in) {
      Serial.println(F("[SD] READ FAIL (could not reopen)"));
      return;
    }
    String readBack = in.readString();
    in.close();
    if (readBack == kTestContent) {
      Serial.println(F("[SD] READ PASS (content verified)"));
    } else {
      Serial.printf("[SD] READ FAIL (expected \"%s\", got \"%s\")\n", kTestContent, readBack.c_str());
      return;
    }
  }

  // --- future Sunny asset directory tree (directories only) ---
  static const char *kDirs[] = {
      "/sunny",
      "/sunny/ui",
      "/sunny/animations",
      "/sunny/animations/idle",
      "/sunny/animations/rage",
      "/sunny/animations/headbang",
      "/sunny/animations/gyrate",
      "/sunny/animations/rail_rider",
      "/sunny/boot",
  };
  int created = 0;
  for (const char *dir : kDirs) {
    if (!SD.exists(dir)) {
      if (SD.mkdir(dir)) created++;
      else Serial.printf("[SD] mkdir FAIL: %s\n", dir);
    }
  }
  Serial.printf("[SD] asset directory tree ready (%d created this boot, %d total)\n", created,
                (int)(sizeof(kDirs) / sizeof(kDirs[0])));

  // --- One-time write probe. The card arrived with a matching hello.txt
  // and the full directory tree already present (prior Sunny work), which
  // made the round-trip guard above skip its write -- so prove THIS
  // firmware can write by creating one probe file if it doesn't exist.
  // Never rewritten on later boots. ---
  static const char *kProbePath = "/sunny_test/write_probe.txt";
  if (!SD.exists(kProbePath)) {
    File probe = SD.open(kProbePath, FILE_WRITE);
    if (probe) {
      probe.print("V1.2.3 SPI-reallocation write probe");
      probe.close();
      File check = SD.open(kProbePath, FILE_READ);
      String content = check ? check.readString() : String("");
      if (check) check.close();
      Serial.println(content == "V1.2.3 SPI-reallocation write probe"
                         ? F("[SD] WRITE PASS (probe written and verified)")
                         : F("[SD] WRITE FAIL (probe verify mismatch)"));
    } else {
      Serial.println(F("[SD] WRITE FAIL (could not create probe)"));
    }
  } else {
    Serial.println(F("[SD] write probe already present from a previous boot"));
  }

  // --- Read-only inventory: the card reports substantial pre-existing
  // content; list the root and /sunny so we know what's on it. ---
  for (const char *listPath : {"/", "/sunny"}) {
    File dir = SD.open(listPath);
    if (!dir || !dir.isDirectory()) continue;
    Serial.printf("[SD] contents of %s:\n", listPath);
    int shown = 0;
    for (File entry = dir.openNextFile(); entry && shown < 24; entry = dir.openNextFile()) {
      Serial.printf("[SD]   %s%s (%lu bytes)\n", entry.name(), entry.isDirectory() ? "/" : "",
                    (unsigned long)entry.size());
      entry.close();
      shown++;
    }
    dir.close();
  }
}

bool sdFileExists(const char *path) { return sdReady && SD.exists(path); }

bool handleSerialFileTransferLine(const String &line) {
  if (!line.startsWith("SFX PUT ")) return false;  // not a transfer line
  int lastSpace = line.lastIndexOf(' ');
  String path = line.substring(8, lastSpace);
  long size = line.substring(lastSpace + 1).toInt();
  if (!sdReady || size <= 0 || size > 4L * 1024 * 1024) {
    Serial.println(F("SFX ERR bad-request"));
    return true;
  }
  // ensure parent directories exist
  for (int i = 1; i < (int)path.length(); i++)
    if (path[i] == '/') { String dir = path.substring(0, i); if (!SD.exists(dir)) SD.mkdir(dir); }
  File out = SD.open(path, FILE_WRITE);
  if (!out) { Serial.println(F("SFX ERR open-failed")); return true; }
  Serial.println(F("SFX READY"));
  static uint8_t buf[1024];
  long received = 0;
  uint32_t lastByteMs = millis();
  while (received < size) {
    int n = Serial.readBytes(buf, min((long)sizeof(buf), size - received));
    if (n > 0) { out.write(buf, n); received += n; lastByteMs = millis(); }
    else if (millis() - lastByteMs > 5000) break;  // stalled
  }
  out.close();
  if (received == size) Serial.printf("SFX OK %ld\n", received);
  else Serial.printf("SFX ERR short %ld/%ld\n", received, size);
  return true;
}
