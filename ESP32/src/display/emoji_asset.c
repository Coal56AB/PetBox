#include "emoji_asset.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "mbedtls/sha256.h"
#include "emoji_color_asset.inc"

enum { EMOJI_IO_BYTES = 8192 }; // Порция чтения или записи карты, байты
typedef enum { ASSET_NO_CARD, ASSET_CHECKING, ASSET_MISSING, ASSET_READY } AssetState_t;
static atomic_int asset_state;      // Сетевой запрос разрешается после проверки карты
static _Atomic(uint8_t *) pending;  // Переданный сетевой задачей проверенный буфер
static _Atomic(uint8_t *) published; // Неизменяемый буфер графической задачи
static const char cache_path[] = "/sd/PETBOX/emoji18-v2.bin";
static const char temp_path[] = "/sd/PETBOX/emoji18-v2.tmp";
static const uint8_t expected_hash[32] = { EMOJI_COLOR_SHA256_BYTES };
static FILE *file;                 // Открытый кэш, владелец аудиозадача
static uint8_t *reading;            // Временный буфер проверяемого кэша
static size_t position;            // Позиция чтения или записи кэша, байты
static mbedtls_sha256_context digest; // Контекст проверки кэша по порциям

size_t EmojiAsset_Size(void)
{
    return EMOJI_COLOR_SIZE;
}

const uint8_t *EmojiAsset_Data(void)
{
    return atomic_load_explicit(&published, memory_order_acquire);
}

bool EmojiAsset_NeedsDownload(void)
{
    return atomic_load(&asset_state) == ASSET_MISSING && !atomic_load(&pending);
}

static bool Matches(const uint8_t hash[32])
{
    return !memcmp(hash, expected_hash, sizeof(expected_hash));
}

bool EmojiAsset_Submit(uint8_t *data, size_t size)
{
    uint8_t hash[32]; // SHA256 всего ресурса
    if (!data || size != EMOJI_COLOR_SIZE || !EmojiAsset_NeedsDownload() ||
            mbedtls_sha256(data, size, hash, 0) || !Matches(hash))
        return false;
    int missing = ASSET_MISSING;
    if (!atomic_compare_exchange_strong(&asset_state, &missing, ASSET_CHECKING))
        return false;
    atomic_store(&pending, data);
    return true;
}

/* На карте остаётся только полностью записанный ресурс с проверенным SHA256. */
void EmojiAsset_Init(bool card)
{
    if (!card)
        return;
    atomic_store(&asset_state, ASSET_MISSING);
    struct stat status;
    if (stat(cache_path, &status) || status.st_size != EMOJI_COLOR_SIZE)
        return;
    reading = heap_caps_malloc(EMOJI_COLOR_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!reading)
        return;
    file = fopen(cache_path, "rb");
    if (!file) {
        heap_caps_free(reading);
        reading = NULL;
        return;
    }
    mbedtls_sha256_init(&digest);
    mbedtls_sha256_starts(&digest, 0);
    atomic_store(&asset_state, ASSET_CHECKING);
}

/* Публикация однократная, поэтому UI не хранит указатель на освобожденный ресурс. */
static void Publish(uint8_t *data)
{
    atomic_store_explicit(&published, data, memory_order_release);
    atomic_store(&asset_state, ASSET_READY);
}

void EmojiAsset_Poll(bool idle)
{
    if (!idle)
        return;
    uint8_t *received = atomic_exchange(&pending, NULL);
    if (received) {
        Publish(received);
        file = fopen(temp_path, "wb");
        position = 0;
    }
    if (!file)
        return;
    size_t bytes = EMOJI_COLOR_SIZE - position;
    if (bytes > EMOJI_IO_BYTES)
        bytes = EMOJI_IO_BYTES;
    if (reading) {
        bool ok = fread(reading + position, 1, bytes, file) == bytes &&
            !mbedtls_sha256_update(&digest, reading + position, bytes);
        position += bytes;
        if (ok && position < EMOJI_COLOR_SIZE)
            return;
        uint8_t hash[32];
        ok = ok && !mbedtls_sha256_finish(&digest, hash) && Matches(hash);
        mbedtls_sha256_free(&digest);
        fclose(file);
        file = NULL;
        if (ok)
            Publish(reading);
        else {
            heap_caps_free(reading);
            atomic_store(&asset_state, ASSET_MISSING);
        }
        reading = NULL;
    } else {
        const uint8_t *data = EmojiAsset_Data();
        bool ok = fwrite(data + position, 1, bytes, file) == bytes;
        position += bytes;
        if (ok && position < EMOJI_COLOR_SIZE)
            return;
        ok = fclose(file) == 0 && ok;
        file = NULL;
        if (ok) {
            unlink(cache_path);
            ok = rename(temp_path, cache_path) == 0;
        }
        if (!ok)
            unlink(temp_path);
    }
}
