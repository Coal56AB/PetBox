#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Аудиозадача единственная работает с кэшем microSD. */
void EmojiAsset_Init(bool card);
void EmojiAsset_Poll(bool idle);

/* Сетевая задача загружает неизменяемый ресурс и передаёт владение аудиозадаче. */
size_t EmojiAsset_Size(void);
bool EmojiAsset_NeedsDownload(void);
bool EmojiAsset_Submit(uint8_t *data, size_t size);

/* После публикации буфер остаётся неизменным до перезагрузки. */
const uint8_t *EmojiAsset_Data(void);
