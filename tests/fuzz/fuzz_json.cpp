// The JSON parser, which reads the settings file and the POTA feed. Whatever
// it accepts must be written out as JSON that reads back the same.
//
//   make fuzz
#include <cstdint>
#include <optional>
#include <string>

#include "fuzz.h"
#include "json.h"

using rigface::Json;

namespace {

/// Every reader, on every value.
void walk(const Json &j, int depth)
{
    FUZZ_CHECK(depth <= 80);               // the parser stops well short of the stack's end
    (void)j.num();
    (void)j.integer();
    (void)j.boolean();
    (void)j.str();
    (void)j.get("frequency");
    (void)j.has("mode");
    if (j.is_array()) {
        for (size_t i = 0; i < j.size(); ++i)
            walk(j.at(i), depth + 1);
        FUZZ_CHECK(j.at(j.size()).is_null());
    }
    for (const auto &kv : j.object())
        walk(kv.second, depth + 1);
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const std::string text(reinterpret_cast<const char *>(data), size);
    const std::optional<Json> doc = Json::parse(text);
    if (!doc)
        return 0;
    walk(*doc, 0);
    const std::string once = doc->dump();
    const std::optional<Json> again = Json::parse(once);
    FUZZ_CHECK(again.has_value());
    FUZZ_CHECK(again->dump() == once);
    FUZZ_CHECK(Json::parse(doc->dump(0)).has_value());
    return 0;
}
