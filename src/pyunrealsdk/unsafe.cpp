#include "pyunrealsdk/pch.h"
#include "pyunrealsdk/unsafe.h"
#include "pyunrealsdk/stubgen.h"
#include "unrealsdk/memory.h"
#include "unrealsdk/unreal/classes/ufunction.h"
#include "unrealsdk/unreal/classes/uobject.h"
#include "unrealsdk/unreal/properties/zproperty.h"
#include "unrealsdk/unreal/structs/ffield.h"
#include "unrealsdk/unreal/structs/fname.h"
#include "unrealsdk/unreal/wrappers/wrapped_array.h"
#include "unrealsdk/unreal/wrappers/wrapped_multicast_delegate.h"
#include "unrealsdk/unreal/wrappers/wrapped_struct.h"
#include "unrealsdk/unrealsdk.h"

#ifdef PYUNREALSDK_INTERNAL

namespace pyunrealsdk::unsafe {

using namespace unrealsdk::unreal;

namespace {

constexpr std::pair<uint8_t, uint8_t> char_to_nibble_and_mask(char character) {
    // NOLINTBEGIN(readability-magic-numbers)
    if ('0' <= character && character <= '9') {
        return {character - '0', 0xF};
    }
    if ('A' <= character && character <= 'F') {
        return {character - 'A' + 0xA, 0xF};
    }
    if ('a' <= character && character <= 'f') {
        return {(character - 'a' + 0xA), 0xF};
    }
    if (character == '?') {
        return {0, 0};
    }
    // NOLINTEND(readability-magic-numbers)
    throw std::invalid_argument(std::format("invalid pattern character {}", character));
}

void parse_pattern(std::string_view hex,
                   std::vector<uint8_t>& bytes,
                   std::vector<uint8_t>& mask,
                   ptrdiff_t& offset) {
    // This is based on the logic in unrealsdk::memory::Pattern, but we make a few adaptations,
    // most handling variable length input, and tweaking the allowed characters.

    // We never get more than one byte per 2 chars - whitespace just means this over-allocates.
    bytes.resize(hex.size() / 2);
    mask.resize(hex.size() / 2);
    std::optional<ptrdiff_t> opt_offset;

    ptrdiff_t idx = 0;
    bool upper_nibble = true;

    for (const auto& character : hex) {
        if (static_cast<uint32_t>(character) > 0x7F) {  // NOLINT(readability-magic-numbers)
            throw std::invalid_argument("Patterns must be ascii");
        }
        if ((std::isspace(character) != 0) || character == '}') {
            continue;
        }
        if (character == '{') {
            if (!upper_nibble) {
                throw std::invalid_argument("Cannot start pattern offset halfway through a byte");
            }
            if (opt_offset.has_value()) {
                throw std::invalid_argument("Cannot set multiple pattern offsets");
            }
            opt_offset = idx;
            continue;
        }

        auto [nibble, nibble_mask] = char_to_nibble_and_mask(character);
        if (upper_nibble) {
            bytes[idx] = nibble << 4;
            mask[idx] = nibble_mask << 4;

            upper_nibble = false;
        } else {
            bytes[idx] |= nibble;
            mask[idx] |= nibble_mask;

            idx++;
            upper_nibble = true;
        }
    }

    if (!upper_nibble) {
        throw std::logic_error("Cannot end pattern halfway through a byte");
    }

    // Fix to the correct size
    bytes.resize(idx);
    mask.resize(idx);
    offset = opt_offset.value_or(0);
}

}  // namespace

void register_module(py::module_& mod) {
    auto unsafe = mod.def_submodule(PYUNREALSDK_STUBGEN_SUBMODULE("unrealsdk", "unsafe"));

    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("malloc", "int"),
        [](size_t len) { return reinterpret_cast<uintptr_t>(unrealsdk::u_malloc(len)); },
        PYUNREALSDK_STUBGEN_DOCSTRING("Calls unreal's malloc function.\n"
                                      "\n"
                                      "This memory is guaranteed to be zero'd.\n"
                                      "\n"
                                      "Args:\n"
                                      "    len: The amount of bytes to allocate.\n"
                                      "Returns:\n"
                                      "    The address of the allocated memory.\n"),
        PYUNREALSDK_STUBGEN_ARG("len"_a, "int", ));
    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("realloc", "int"),
        [](uintptr_t original, size_t len) {
            return reinterpret_cast<uintptr_t>(
                unrealsdk::u_realloc(reinterpret_cast<void*>(original), len));
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Calls unreal's realloc function.\n"
            "\n"
            "This *does not* zero bytes after the original allocation.\n"
            "\n"
            "Args:\n"
            "    original: The address of the original memory to re-allocate.\n"
            "    len: The amount of bytes to allocate.\n"
            "Returns:\n"
            "    The address of the re-allocated memory.\n"),
        PYUNREALSDK_STUBGEN_ARG("original"_a, "int", ), PYUNREALSDK_STUBGEN_ARG("len"_a, "int", ));
    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("free", "None"),
        [](uintptr_t data) { unrealsdk::u_free(reinterpret_cast<void*>(data)); },
        PYUNREALSDK_STUBGEN_DOCSTRING("Calls unreal's free function.\n"
                                      "\n"
                                      "Args:\n"
                                      "    data: The address of the memory to free.\n"),
        PYUNREALSDK_STUBGEN_ARG("data"_a, "int", ));

    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("get_exe_range", "tuple[int, int]"),
        unrealsdk::memory::get_exe_range,
        PYUNREALSDK_STUBGEN_DOCSTRING("Gets the address range covered by the exe's module.\n"
                                      "\n"
                                      "Returns:\n"
                                      "    A tuple of the exe start address and it's length.\n"));

    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("sigscan", "int | None"),
        [](std::string_view pattern, std::optional<uintptr_t> start,
           std::optional<uintptr_t> size) -> py::object {
            if (start.has_value() != size.has_value()) {
                throw std::invalid_argument("size and start must both be given");
            }
            if (!start.has_value()) {
                auto [exe_start, exe_size] = unrealsdk::memory::get_exe_range();
                start = exe_start;
                size = exe_size;
            }

            std::vector<uint8_t> bytes;
            std::vector<uint8_t> mask;
            ptrdiff_t offset = 0;
            parse_pattern(pattern, bytes, mask, offset);

            const auto addr =
                unrealsdk::memory::sigscan(bytes.data(), mask.data(), bytes.size(), *start, *size);
            if (addr == 0) {
                return py::none{};
            }
            return py::int_{addr + offset};
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Perform a sigscan.\n"
            "\n"
            "Sigscan patterns are specified as a string, accepting the following characters:\n"
            "- \"0123456789ABCDEFabcdef\": Match the given hex nibble.\n"
            "- \"?\": Wildcard, match any nibble.\n"
            "- \" \\f\\n\\r\\t\\v\": Ignored. Non-ASCII whitespace is not allowed.\n"
            "- \"{}\": Return the address of the opening bracket. Only one per pattern.\n"
            "\n"
            "Other characters are not allowed.\n"
            "\n"
            "Args:\n"
            "    pattern: The pattern string.\n"
            "    start: Start scanning from this address. Defaults to the exe range.\n"
            "    size: Scan for this many bytes. Defaults to the exe range.\n"
            "Returns:\n"
            "    The scanned for address, or None if not found.\n"),
        PYUNREALSDK_STUBGEN_ARG("pattern"_a, "str", ),
        PYUNREALSDK_STUBGEN_ARG("start"_a, "int | None", "None") = std::nullopt,
        PYUNREALSDK_STUBGEN_ARG("size"_a, "int | None", "None") = std::nullopt);

    PYUNREALSDK_STUBGEN_OVERLOAD_N("sigscan", "int | None")
    PYUNREALSDK_STUBGEN_ARG_N("pattern"_a, "str", )

    PYUNREALSDK_STUBGEN_OVERLOAD_N("sigscan", "int | None")
    PYUNREALSDK_STUBGEN_ARG_N("pattern"_a, "str", )
    PYUNREALSDK_STUBGEN_ARG_N("start"_a, "int", )
    PYUNREALSDK_STUBGEN_ARG_N("size"_a, "int", )

    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("fname_to_idx_num", "tuple[int, int]"),
        [](FName name) {
            // HACK: the actual fields on FName are private - and I don't really want to expose them
            // This *is* the unsafe module, so lets just make a copy of it
            struct FNameProxy {
                uint32_t index;
                uint32_t number;
            } proxy{};
            static_assert(sizeof(name) == sizeof(proxy));

            memcpy(&proxy, &name, sizeof(name));
            return std::make_pair(proxy.index, proxy.number);
        },
        PYUNREALSDK_STUBGEN_DOCSTRING("Converts an FName string to it's index and number.\n"
                                      "\n"
                                      "Args:\n"
                                      "    name: The string to convert.\n"
                                      "Returns:\n"
                                      "    A tuple of the index and number.\n"),
        PYUNREALSDK_STUBGEN_ARG("name"_a, "str", ));
    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("fname_from_idx_num", "str"),
        [](uint32_t index, uint32_t number) { return FName{index, number}; },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Converts an FName index and number back into its string representation.\n"
            "\n"
            "Args:\n"
            "    index: The FName index to convert.\n"
            "    number: The FName number to convert.\n"
            "Returns:\n"
            "    The string representation.\n"),
        PYUNREALSDK_STUBGEN_ARG("index"_a, "int", ), PYUNREALSDK_STUBGEN_ARG("number"_a, "int", ));

    // NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define BASIC_CASTER(caster_name, type, type_name)                               \
    unsafe.def(                                                                  \
        PYUNREALSDK_STUBGEN_FUNC(caster_name, type_name),                        \
        [](uintptr_t address) { return reinterpret_cast<type*>(address); },      \
        PYUNREALSDK_STUBGEN_DOCSTRING("Cast a raw address to a " type_name ".\n" \
                                      "\n"                                       \
                                      "Args:\n"                                  \
                                      "    address: The address to cast.\n"      \
                                      "Returns:\n"                               \
                                      "    A " type_name " instance.\n"),        \
        PYUNREALSDK_STUBGEN_ARG("address"_a, "int", ))

    BASIC_CASTER("cast_uobject", UObject, "UObject");
    BASIC_CASTER("cast_ffield", FField, "FField");
    BASIC_CASTER("cast_ffieldclass", FFieldClass, "FFieldClass");

    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("cast_wrappedarray", "WrappedArray"),
        [](uintptr_t address, ZProperty* type) {
            return WrappedArray{type, reinterpret_cast<TArray<void>*>(address)};
        },
        PYUNREALSDK_STUBGEN_DOCSTRING("Cast a raw address to a WrappedArray.\n"
                                      "\n"
                                      "Args:\n"
                                      "    address: The address to cast.\n"
                                      "    type: The type of the array elements.\n"
                                      "Returns:\n"
                                      "    A WrappedArray instance.\n"),
        PYUNREALSDK_STUBGEN_ARG("address"_a, "int", ),
        PYUNREALSDK_STUBGEN_ARG("type"_a, "ZProperty", ));

    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("cast_wrappedmulticastdelegate", "WrappedMulticastDelegate"),
        [](uintptr_t address, UFunction* signature) {
            return WrappedMulticastDelegate{signature,
                                            reinterpret_cast<TArray<FScriptDelegate>*>(address)};
        },
        PYUNREALSDK_STUBGEN_DOCSTRING("Cast a raw address to a WrappedMulticastDelegate.\n"
                                      "\n"
                                      "Args:\n"
                                      "    address: The address to cast.\n"
                                      "    signature: The signature of the delegate.\n"
                                      "Returns:\n"
                                      "    A WrappedMulticastDelegate instance.\n"),
        PYUNREALSDK_STUBGEN_ARG("address"_a, "int", ),
        PYUNREALSDK_STUBGEN_ARG("signature"_a, "UFunction", ));

    unsafe.def(
        PYUNREALSDK_STUBGEN_FUNC("cast_wrappedstruct", "WrappedStruct"),
        [](uintptr_t address, UStruct* type) {
            return WrappedStruct{type, reinterpret_cast<void*>(address)};
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Cast a raw address to a WrappedStruct.\n"
            "\n"
            "This creates a non-owning struct, like reading one off of an object, *not* like\n"
            "when you make your own. You'll have to manually free it and all its contents.\n"
            "\n"
            "Args:\n"
            "    address: The address to cast.\n"
            "    type: The type of the struct.\n"
            "Returns:\n"
            "    A WrappedStruct instance.\n"),
        PYUNREALSDK_STUBGEN_ARG("address"_a, "int", ),
        PYUNREALSDK_STUBGEN_ARG("type"_a, "UStruct", ));
}

}  // namespace pyunrealsdk::unsafe

#endif
