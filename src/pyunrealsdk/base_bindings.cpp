#include "pyunrealsdk/pch.h"
#include "pyunrealsdk/base_bindings.h"
#include "pyunrealsdk/logging.h"
#include "pyunrealsdk/stubgen.h"
#include "pyunrealsdk/unreal_bindings/uenum.h"
#include "pyunrealsdk/unreal_bindings/wrapped_struct.h"
#include "unrealsdk/config.h"
#include "unrealsdk/unreal/classes/uclass.h"
#include "unrealsdk/unreal/classes/uenum.h"
#include "unrealsdk/unreal/classes/uobject.h"
#include "unrealsdk/unreal/classes/uscriptstruct.h"
#include "unrealsdk/unreal/find_class.h"
#include "unrealsdk/unreal/namedobjectcache.h"
#include "unrealsdk/unreal/structs/fname.h"
#include "unrealsdk/unreal/wrappers/gobjects.h"
#include "unrealsdk/unreal/wrappers/wrapped_struct.h"
#include "unrealsdk/unrealsdk.h"
#include "unrealsdk/utils.h"

#ifdef PYUNREALSDK_INTERNAL

namespace pyunrealsdk {

using namespace unrealsdk::unreal;

namespace {

NamedObjectCache<UScriptStruct> scriptstruct_cache{};
NamedObjectCache<UEnum> enum_cache{};

/**
 * @brief Finds an object from a name cache, where the name might be fully qualified.
 * @note Throws if unable to find.
 *
 * @tparam CachedType The type of the cached object.
 * @tparam StrGetterFunc The type of the string getter.
 * @tparam NameGetterFunc The type of the string getter.
 * @param name The name to lookup.
 * @param fully_qualified If the name is fully qualified, or nullopt to autodetect.
 * @param error_type_name The type name to use in "couldn't find" errors.
 * @param str_getter The getter function to use on fully qualified names, called with a wstring.
 * @param name_getter The getter function to use with partial names, called with an fname.
 * @return The cached value, or it's default if unable to find.
 */
template <typename CachedType, typename StrGetterFunc, typename NameGetterFunc>
CachedType find_cached_potentially_qualified(const std::wstring& name,
                                             std::optional<bool> fully_qualified,
                                             const std::string& error_type_name,
                                             StrGetterFunc str_getter,
                                             NameGetterFunc fname_getter) {
    if (!fully_qualified.has_value()) {
        fully_qualified = name.find_first_of(L".:") != std::string::npos;
    }

    auto val = fully_qualified.value() ? str_getter(name) : fname_getter(FName{name});

    if (val == nullptr) {
        throw std::invalid_argument(
            std::format("Couldn't find {} '{}'", error_type_name, unrealsdk::utils::narrow(name)));
    }

    return val;
}

/**
 * @brief Recursively merges two toml tables.
 *
 * @param base The base table. Modified in place.
 * @param overrides The overrides tables.
 */
// NOLINTNEXTLINE(misc-const-correctness)
void recursive_merge_table(py::dict& base, const py::dict& overrides) {
    for (auto [key, value] : overrides) {
        if (py::isinstance<py::dict>(value) && base.contains(key)) {
            // NOLINTNEXTLINE(misc-const-correctness)
            auto base_value = base[key];
            if (py::isinstance<py::dict>(base_value)) {
                auto base_dict = base_value.cast<py::dict>();
                const auto overrides_dict = value.cast<py::dict>();
                recursive_merge_table(base_dict, overrides_dict);
                continue;
            }
        }
        base[key] = value;
    }
}

/**
 * @brief Creates the config dict, and adds it to the given module.
 *
 * @param mod The module to add the config dict to.
 */
void create_and_add_config_dict(const py::module_& mod) {
    PYUNREALSDK_STUBGEN_MODULE_N("unrealsdk")

    // We want to copy the full, merged, unrealsdk config into Python.
    // Only a few basic accessors into the config dict are exposed, since we can't safely expose
    // the toml objects across dlls.
    // Properly converting toml from the C++ side into Python is also a bit awkward, with all the
    // different types.

    // Instead, to get everything in Python more easily, we'll just load the config files directly
    // in Python to begin with.

    const auto load_config_file = [](const std::filesystem::path&& path) -> py::object {
        if (!std::filesystem::exists(path)) {
            return py::none{};
        }

        try {
            const py::dict globals{"path"_a = path};
            py::exec(
                "import tomllib\n"
                "with path.open(\"rb\") as file:\n"
                "    config = tomllib.load(file)\n",
                globals);
            return globals["config"];

        } catch (const std::exception& ex) {
            LOG(ERROR, "Failed to load {}", path.string());
            logging::log_python_exception(ex);
            return py::none{};
        }
    };

    auto base_config = load_config_file(unrealsdk::config::get_base_config_file_path());
    auto user_config = load_config_file(unrealsdk::config::get_user_config_file_path());

    if (!py::isinstance<py::dict>(base_config)) {
        if (py::isinstance<py::dict>(user_config)) {
            // Only user config got loaded
            mod.attr("config") = user_config;
            return;
        }
        // No config files got loaded, just create a default dict
        mod.attr("config") = py::dict{};
        return;
    }
    if (!py::isinstance<py::dict>(user_config)) {
        // Only base config got loaded
        mod.attr("config") = base_config;
        return;
    }

    // Both configs were loaded, we need to merge them
    auto base_dict = base_config.cast<py::dict>();
    const auto user_dict = user_config.cast<py::dict>();
    recursive_merge_table(base_dict, user_dict);
    mod.attr(PYUNREALSDK_STUBGEN_ATTR("config", "Mapping[str, Any]")) = base_dict;
}

}  // namespace

UClass* evaluate_class_arg(const std::variant<UClass*, std::wstring>& cls_arg,
                           std::optional<bool> fully_qualified) {
    // empty line for formatting
    if (std::holds_alternative<UClass*>(cls_arg)) {
        auto cls_ptr = std::get<UClass*>(cls_arg);
        if (cls_ptr == nullptr) {
            throw std::invalid_argument("Passed class was null!");
        }
        return cls_ptr;
    }

    const auto cls_name = std::get<std::wstring>(cls_arg);
    auto cls_ptr = find_cached_potentially_qualified<UClass*>(
        cls_name, fully_qualified, "class",
        [](const std::wstring& name) { return unrealsdk::unreal::find_class(name); },
        [](const FName& name) { return unrealsdk::unreal::find_class(name); });

    return cls_ptr;
}

UScriptStruct* evaluate_scriptstruct_arg(
    const std::variant<UScriptStruct*, std::wstring>& struct_arg,
    std::optional<bool> fully_qualified) {
    // empty line for formatting
    if (std::holds_alternative<UScriptStruct*>(struct_arg)) {
        auto struct_ptr = std::get<UScriptStruct*>(struct_arg);
        if (struct_ptr == nullptr) {
            throw std::invalid_argument("Passed struct was null!");
        }
        return struct_ptr;
    }

    const auto struct_name = std::get<std::wstring>(struct_arg);
    auto struct_ptr = find_cached_potentially_qualified<UScriptStruct*>(
        struct_name, fully_qualified, "struct",
        [](const std::wstring& name) { return scriptstruct_cache.find(name); },
        [](const FName& name) { return scriptstruct_cache.find(name); });

    return struct_ptr;
}

void register_base_bindings(py::module_& mod) {
    PYUNREALSDK_STUBGEN_MODULE_N("unrealsdk")

    mod.def(
        PYUNREALSDK_STUBGEN_FUNC("find_class", "UClass"),
        [](const std::wstring& name, std::optional<bool> fully_qualified) {
            return find_cached_potentially_qualified<UClass*>(
                name, fully_qualified, "class",
                [](const std::wstring& name) { return unrealsdk::unreal::find_class(name); },
                [](const FName& name) { return unrealsdk::unreal::find_class(name); });
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Finds a class by name.\n"
            "\n"
            "Throws a ValueError if not found.\n"
            "\n"
            "Args:\n"
            "    name: The class name.\n"
            "    fully_qualified: If the class name is fully qualified, or None (the default)\n"
            "                     to autodetect.\n"
            "Returns:\n"
            "    The unreal class.\n"),
        PYUNREALSDK_STUBGEN_ARG("name"_a, "str", ),
        PYUNREALSDK_STUBGEN_ARG("fully_qualified"_a, "bool | None", "None") = std::nullopt);

    mod.def(
        PYUNREALSDK_STUBGEN_FUNC("find_enum", "type[_GenericUnrealEnum]"),
        [](const std::wstring& name, std::optional<bool> fully_qualified) {
            auto enum_obj = find_cached_potentially_qualified<UEnum*>(
                name, fully_qualified, "enum",
                [](const std::wstring& name) { return enum_cache.find(name); },
                [](const FName& name) { return enum_cache.find(name); });

            return unreal::enum_as_py_enum(enum_obj);
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Finds an enum by name.\n"
            "\n"
            "Throws a ValueError if not found.\n"
            "\n"
            "Args:\n"
            "    name: The enum name.\n"
            "    fully_qualified: If the enum name is fully qualified, or None (the default)\n"
            "                     to autodetect.\n"
            "Returns:\n"
            "    The unreal enum.\n"),
        PYUNREALSDK_STUBGEN_ARG("name"_a, "str", ),
        PYUNREALSDK_STUBGEN_ARG("fully_qualified"_a, "bool | None", "None") = std::nullopt);

    mod.def(
        PYUNREALSDK_STUBGEN_FUNC("make_struct", "WrappedStruct"),
        [](const std::wstring& name, std::optional<bool> fully_qualified,
           const py::kwargs& kwargs) {
            auto type = find_cached_potentially_qualified<UScriptStruct*>(
                name, fully_qualified, "struct",
                [](const std::wstring& name) { return scriptstruct_cache.find(name); },
                [](const FName& name) { return scriptstruct_cache.find(name); });

            const py::args empty_args{};
            return unreal::make_struct(type, empty_args, kwargs);
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Finds and constructs a WrappedStruct by name.\n"
            "\n"
            "Args:\n"
            "    name: The struct name.\n"
            "    fully_qualified: If the struct name is fully qualified, or None (the\n"
            "                     default) to autodetect.\n"
            "    **kwargs: Fields on the struct to initialize.\n"
            "Returns:\n"
            "    The newly constructed struct.\n"),
        PYUNREALSDK_STUBGEN_ARG("name"_a, "str", ),
        PYUNREALSDK_STUBGEN_ARG("fully_qualified"_a, "bool | None", "None") = std::nullopt,
        PYUNREALSDK_STUBGEN_POS_ONLY());
    PYUNREALSDK_STUBGEN_ARG_N("**kwargs"_a, "Any", )

    mod.def(
        PYUNREALSDK_STUBGEN_FUNC("find_object", "UObject"),
        [](const std::variant<UClass*, std::wstring>& cls_arg, const std::wstring& name) {
            auto val = unrealsdk::find_object(evaluate_class_arg(cls_arg, std::nullopt), name);
            if (val == nullptr) {
                throw std::invalid_argument(
                    std::format("Couldn't find object '{}'", unrealsdk::utils::narrow(name)));
            }
            return val;
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Finds an object by name.\n"
            "\n"
            "Throws a ValueError if not found.\n"
            "\n"
            "Args:\n"
            "    cls: The object's class, or class name. If given as the name, always\n"
            "         autodetects if fully qualified - call find_class() directly if you need\n"
            "         to specify.\n"
            "    name: The object's name.\n"
            "Returns:\n"
            "    The unreal object.\n"),
        PYUNREALSDK_STUBGEN_ARG("cls"_a, "UClass | str", ),
        PYUNREALSDK_STUBGEN_ARG("name"_a, "str", ));

    mod.def(
        PYUNREALSDK_STUBGEN_FUNC("find_all", "Iterable[UObject]"),
        [](const std::variant<UClass*, std::wstring>& cls_arg, bool exact) {
            auto cls_ptr = evaluate_class_arg(cls_arg, std::nullopt);
            const auto gobjects = unrealsdk::gobjects();

            /*
            This looks stupid, but it works, and it's survived several attempts to replace it.

            A generator could trivially fetch the first few values quicker, but we don't expect
            early exits to be a common use case, we optimize for iterating through everything.

            The total number of objects is orders of magnitudes above the number we return, so using
            these optimized STL functions to iterate through everything has just outweighed the
            benefits of every other attempt so far.
            */
            std::vector<UObject*> results{};
            if (exact) {
                std::copy_if(gobjects.begin(), GObjects::end(), std::back_inserter(results),
                             [cls_ptr](UObject* obj) { return obj->Class() == cls_ptr; });
            } else {
                std::copy_if(gobjects.begin(), GObjects::end(), std::back_inserter(results),
                             [cls_ptr](UObject* obj) { return obj->is_instance(cls_ptr); });
            }

            return results;
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Finds all instances of a class.\n"
            "\n"
            "Args:\n"
            "    cls: The object's class, or class name. If given as the name, always\n"
            "         autodetects if fully qualified - call find_class() directly if you need\n"
            "         to specify.\n"
            "    exact: If true (the default), only finds exact class matches. If false, also\n"
            "           matches subclasses.\n"
            "Returns:\n"
            "    An iterator over all instances of the class.\n"),
        PYUNREALSDK_STUBGEN_ARG("cls"_a, "UClass | str", ),
        PYUNREALSDK_STUBGEN_ARG("exact"_a, "bool", "True") = true);

    mod.def(
        PYUNREALSDK_STUBGEN_FUNC("construct_object", "UObject"),
        [](const std::variant<UClass*, std::wstring>& cls_arg, UObject* outer, const FName& name,
           uint64_t flags, UObject* template_obj) {
            auto cls = evaluate_class_arg(cls_arg, std::nullopt);
            auto val = unrealsdk::construct_object(cls, outer, name, flags, template_obj);

            if (val == nullptr) {
                throw std::runtime_error(std::format(
                    "Failed to construct object! cls: {}, outer: {}, name: {}", cls->Name(),
                    unrealsdk::utils::narrow(outer->get_path_name()), name));
            }
            return val;
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Constructs a new object.\n"
            "\n"
            "Args:\n"
            "    cls: The class to construct, or it's name. Required. If given as the name,\n"
            "         always autodetects if fully qualified - call find_class() directly if\n"
            "         you need to specify.\n"
            "    outer: The outer object to construct the new object under. Required.\n"
            "    name: The new object's name.\n"
            "    flags: Object flags to set.\n"
            "    template_obj: The template object to use.\n"
            "Returns:\n"
            "    The constructed object.\n"),
        PYUNREALSDK_STUBGEN_ARG("cls"_a, "UClass | str", ),
        PYUNREALSDK_STUBGEN_ARG("outer"_a, "UObject | None", ),
        PYUNREALSDK_STUBGEN_ARG("name"_a, "str", "\"None\"") = FName{},
        PYUNREALSDK_STUBGEN_ARG("flags"_a, "int", "0") = 0,
        PYUNREALSDK_STUBGEN_ARG("template_obj"_a, "UObject | None", "None") = nullptr);

    mod.def(
        PYUNREALSDK_STUBGEN_FUNC("load_package", "UObject"),
        [](const std::wstring& name, uint32_t flags) {
            UObject* ret = nullptr;
            {
                const py::gil_scoped_release gil;
                ret = unrealsdk::load_package(name, flags);
            }
            return ret;
        },
        PYUNREALSDK_STUBGEN_DOCSTRING(
            "Loads a package, and all it's contained objects.\n"
            "\n"
            "This function may block for several seconds while the package is loaded.\n"
            "\n"
            "Args:\n"
            "    name: The package's name.\n"
            "    flags: The loading flags to use.\n"
            "Returns:\n"
            "    The loaded `Package` object.\n"),
        PYUNREALSDK_STUBGEN_ARG("name"_a, "str", ),
        PYUNREALSDK_STUBGEN_ARG("flags"_a, "int", "0") = 0);

    create_and_add_config_dict(mod);
}

}  // namespace pyunrealsdk

#endif
