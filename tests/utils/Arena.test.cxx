// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "utils/Arena.hxx"
#include "utils/JsonArenaAllocator.hxx"
#include <ArduinoJson.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unity.h>

using namespace daliMQTT::memory;

namespace {

size_t buildNamesJsonNearLimit(char* dst, const size_t dstCap, const size_t targetMaxBytes, size_t& outEntryCount) {
    size_t pos = 0;
    dst[pos++] = '{';
    outEntryCount = 0;

    for (size_t idx = 0; idx < 120; ++idx) {
        char entry[64];
        const int n =
            snprintf(entry, sizeof(entry), "%s\"%06X\":\"DALI Light Unit %02u\"", (outEntryCount > 0) ? "," : "",
                     static_cast<unsigned>(idx + 1), static_cast<unsigned>(idx + 1));
        if (n <= 0) {
            break;
        }
        const size_t entryLen = static_cast<size_t>(n);
        if (pos + entryLen + 2 > targetMaxBytes || pos + entryLen + 2 > dstCap) {
            break;
        }
        memcpy(dst + pos, entry, entryLen);
        pos += entryLen;
        outEntryCount++;
    }

    dst[pos++] = '}';
    dst[pos] = '\0';
    return pos;
}

} // namespace

static void test_arena_alignment_and_exhaustion() {
    alignas(16) uint8_t backing[128]{};
    Arena arena(backing, sizeof(backing));

    TEST_ASSERT_TRUE(arena.isValid());
    TEST_ASSERT_EQUAL_UINT32(0, arena.used());
    TEST_ASSERT_EQUAL_UINT32(sizeof(backing), arena.capacity());

    TEST_ASSERT_NULL(arena.allocate(0, 1));
    TEST_ASSERT_EQUAL_UINT32(0, arena.used());

    void* p1 = arena.allocate(1, 1);
    TEST_ASSERT_NOT_NULL(p1);
    TEST_ASSERT_EQUAL_UINT32(1, arena.used());

    void* p4 = arena.allocate(3, 4);
    TEST_ASSERT_NOT_NULL(p4);
    TEST_ASSERT_EQUAL_UINT32(0, reinterpret_cast<uintptr_t>(p4) % 4U);

    void* p8 = arena.allocate(5, 8);
    TEST_ASSERT_NOT_NULL(p8);
    TEST_ASSERT_EQUAL_UINT32(0, reinterpret_cast<uintptr_t>(p8) % 8U);

    void* p16 = arena.allocate(16, 16);
    TEST_ASSERT_NOT_NULL(p16);
    TEST_ASSERT_EQUAL_UINT32(0, reinterpret_cast<uintptr_t>(p16) % 16U);

    const size_t usedBeforeFail = arena.used();
    TEST_ASSERT_NULL(arena.allocate(sizeof(backing) - usedBeforeFail + 1, 1));
    TEST_ASSERT_EQUAL_UINT32(usedBeforeFail, arena.used());

    TEST_ASSERT_NOT_NULL(arena.allocate(1, 1));
    const size_t usedBeforePadFail = arena.used();
    const size_t rem = arena.capacity() - usedBeforePadFail;
    TEST_ASSERT_NULL(arena.allocate(rem, 16));
    TEST_ASSERT_EQUAL_UINT32(usedBeforePadFail, arena.used());

    arena.reset();
    TEST_ASSERT_EQUAL_UINT32(0, arena.used());
    TEST_ASSERT_NOT_NULL(arena.allocate(sizeof(backing), 1));
    TEST_ASSERT_EQUAL_UINT32(sizeof(backing), arena.used());
}

static void test_arena_create_and_move_semantics() {
    struct TrivialItem {
        uint32_t a;
        uint16_t b;
    };

    Arena owned(64);
    TEST_ASSERT_TRUE(owned.isValid());

    auto* item = owned.create<TrivialItem>(0x12345678U, static_cast<uint16_t>(42));
    TEST_ASSERT_NOT_NULL(item);
    TEST_ASSERT_EQUAL_HEX32(0x12345678U, item->a);
    TEST_ASSERT_EQUAL_UINT16(42, item->b);

    const size_t usedBeforeMove = owned.used();
    Arena moved(std::move(owned));
    TEST_ASSERT_FALSE(owned.isValid());
    TEST_ASSERT_TRUE(moved.isValid());
    TEST_ASSERT_EQUAL_UINT32(usedBeforeMove, moved.used());

    Arena assigned(16);
    assigned = std::move(moved);
    TEST_ASSERT_FALSE(moved.isValid());
    TEST_ASSERT_TRUE(assigned.isValid());
    TEST_ASSERT_EQUAL_UINT32(usedBeforeMove, assigned.used());
}

static void test_json_arena_allocator_reallocate() {
    StaticArena<512> arena;
    JsonArenaAllocator alloc(arena);

    TEST_ASSERT_NULL(alloc.allocate(0));
    TEST_ASSERT_EQUAL_UINT32(0, arena.used());

    auto* buf = static_cast<uint8_t*>(alloc.reallocate(nullptr, 24));
    TEST_ASSERT_NOT_NULL(buf);
    for (uint8_t i = 0; i < 24; ++i) {
        buf[i] = static_cast<uint8_t>(0xA0U + i);
    }

    const size_t usedAfterAlloc = arena.used();
    auto* shrunk = static_cast<uint8_t*>(alloc.reallocate(buf, 12));
    TEST_ASSERT_EQUAL_PTR(buf, shrunk);
    TEST_ASSERT_EQUAL_UINT32(usedAfterAlloc, arena.used());
    for (uint8_t i = 0; i < 12; ++i) {
        TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(0xA0U + i), shrunk[i]);
    }

    auto* grown = static_cast<uint8_t*>(alloc.reallocate(shrunk, 64));
    TEST_ASSERT_NOT_NULL(grown);
    TEST_ASSERT_TRUE(grown != shrunk);
    for (uint8_t i = 0; i < 12; ++i) {
        TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(0xA0U + i), grown[i]);
    }

    TEST_ASSERT_NULL(alloc.reallocate(grown, 0));

    const size_t usedBeforeOom = arena.used();
    TEST_ASSERT_NULL(alloc.reallocate(grown, 1024));
    TEST_ASSERT_EQUAL_UINT32(usedBeforeOom, arena.used());
    for (uint8_t i = 0; i < 12; ++i) {
        TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(0xA0U + i), grown[i]);
    }
}

static void test_names_json_stress_in_bridge_and_api_arenas() {
    auto rawNamesBuf = std::make_unique<char[]>(3072);
    size_t entryCount = 0;
    const size_t rawLen = buildNamesJsonNearLimit(rawNamesBuf.get(), 3072, 3070, entryCount);

    TEST_ASSERT_TRUE(entryCount >= 80);
    TEST_ASSERT_TRUE(rawLen >= 3000 && rawLen < 3072);

    {
        auto bridgeArena = std::make_unique<StaticArena<10240>>();
        auto* ioBuf = static_cast<char*>(bridgeArena->allocate(3072));
        TEST_ASSERT_NOT_NULL(ioBuf);
        memcpy(ioBuf, rawNamesBuf.get(), rawLen + 1);

        const char* incomingPatch = R"({"000001":"Updated Light 01","000002":null,"000003":""})";
        JsonDocument incoming;
        TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(incoming, incomingPatch).code());
        TEST_ASSERT_TRUE(incoming.is<JsonObject>());

        JsonDocument currentNames;
        TEST_ASSERT_EQUAL(DeserializationError::Ok,
                          deserializeJson(currentNames, static_cast<const char*>(ioBuf)).code());
        TEST_ASSERT_TRUE(currentNames.is<JsonObject>());
        TEST_ASSERT_FALSE(currentNames.overflowed());

        for (JsonPair kv : incoming.as<JsonObject>()) {
            if (kv.value().isNull() || (kv.value().is<const char*>() && kv.value().as<const char*>()[0] == '\0')) {
                currentNames.remove(kv.key().c_str());
            } else {
                currentNames[kv.key()] = kv.value();
            }
        }
        TEST_ASSERT_FALSE(currentNames.overflowed());

        const size_t outSize = measureJson(currentNames) + 1;
        TEST_ASSERT_TRUE(outSize <= 3072);

        const size_t written = serializeJson(currentNames, ioBuf, 3072);
        TEST_ASSERT_EQUAL_UINT32(outSize - 1, written);
        TEST_ASSERT_TRUE(bridgeArena->used() <= bridgeArena->capacity());

        JsonDocument verify;
        TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(verify, ioBuf, written).code());
        TEST_ASSERT_EQUAL_STRING("Updated Light 01", verify["000001"].as<const char*>());
        TEST_ASSERT_TRUE(verify["000002"].isNull());
        TEST_ASSERT_TRUE(verify["000003"].isNull());
        TEST_ASSERT_EQUAL_STRING("DALI Light Unit 04", verify["000004"].as<const char*>());
    }

    {
        auto apiArena = std::make_unique<StaticArena<8192>>();
        auto* bodyBuf = static_cast<char*>(apiArena->allocate(rawLen + 1));
        TEST_ASSERT_NOT_NULL(bodyBuf);
        memcpy(bodyBuf, rawNamesBuf.get(), rawLen + 1);

        JsonArenaAllocator allocator(*apiArena);
        JsonDocument filter(&allocator);
        filter.to<JsonObject>();
        JsonDocument doc(&allocator);
        TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(doc, static_cast<const char*>(bodyBuf), rawLen,
                                                                    DeserializationOption::Filter(filter))
                                                        .code());
        TEST_ASSERT_FALSE(doc.overflowed());
        TEST_ASSERT_TRUE(doc.is<JsonObject>());
        TEST_ASSERT_TRUE(apiArena->used() <= apiArena->capacity());

        auto validateObject = [&](const char* payload) -> bool {
            apiArena->reset();
            const size_t len = strlen(payload);
            auto* pBuf = static_cast<char*>(apiArena->allocate(len + 1));
            TEST_ASSERT_NOT_NULL(pBuf);
            memcpy(pBuf, payload, len + 1);

            JsonArenaAllocator a(*apiArena);
            JsonDocument f(&a);
            f.to<JsonObject>();
            JsonDocument d(&a);
            const auto err = deserializeJson(d, static_cast<const char*>(pBuf), len, DeserializationOption::Filter(f));
            return err == DeserializationError::Ok && d.is<JsonObject>();
        };

        TEST_ASSERT_TRUE(validateObject("{}"));
        TEST_ASSERT_FALSE(validateObject("[1,2,3]"));
        TEST_ASSERT_FALSE(validateObject("123"));
        TEST_ASSERT_FALSE(validateObject(R"("text")"));
        TEST_ASSERT_FALSE(validateObject(R"({"000001":"Kitchen")"));
        TEST_ASSERT_FALSE(validateObject(R"({"000001":invalid})"));
    }
}

void run_arena_allocator_tests() {
    RUN_TEST(test_arena_alignment_and_exhaustion);
    RUN_TEST(test_arena_create_and_move_semantics);
    RUN_TEST(test_json_arena_allocator_reallocate);
    RUN_TEST(test_names_json_stress_in_bridge_and_api_arenas);
}