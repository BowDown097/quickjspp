#pragma once
#include "function_wrapping.h"
#include <cinttypes>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <unordered_map>
#include <utility>
#include <variant>

namespace qjs
{
    namespace detail
    {
        struct property_list
        {
            JSContext* ctx{};
            JSPropertyEnum* props{};
            uint32_t length{};

            ~property_list()
            {
                if (props)
                {
                    for (uint32_t i = 0; i < length; ++i)
                        JS_FreeAtom(ctx, props[i].atom);
                    js_free(ctx, props);
                }
            }
        };

        template<typename Key, typename Value, template<typename> typename Container = std::vector>
        Container<std::pair<Key, Value>> get_property_entries(JSContext* ctx, JSValueConst v)
        {
            if (!JS_IsObject(v))
                throw exception(ctx, JS_TYPE_ERROR, "Value is not an object");

            property_list list{ctx};
            if (JS_GetOwnPropertyNames(ctx, &list.props, &list.length, v, JS_GPN_STRING_MASK) != 0)
                throw exception(ctx, JS_INTERNAL_ERROR, "Could not get properties of value");

            return make_from_range<Container<std::pair<Key, Value>>>(
                std::views::iota(static_cast<uint32_t>(0), list.length)
                | std::views::transform([&](uint32_t i) {
                    return std::make_pair(
                        unwrap_free<Key>(ctx, JS_AtomToValue(ctx, list.props[i].atom)),
                        unwrap_free<Value>(ctx, JS_GetProperty(ctx, v, list.props[i].atom)));
                  })
                | std::views::common);
        }

        template<typename R, typename... Args>
        static auto unwrap_function(
            JSContext* ctx, JSValue func_obj, JSValue this_obj = JS_UNDEFINED)
        {
            if (!JS_IsFunction(ctx, func_obj))
                throw exception(ctx, JS_TYPE_ERROR, "Value is not callable");

            auto scoped_func = std::make_shared<scoped_jsvalue>(ctx, JS_DupValue(ctx, func_obj));
            auto scoped_this = std::make_shared<scoped_jsvalue>(ctx, JS_DupValue(ctx, this_obj));

            return [ctx, scoped_func = std::move(scoped_func), scoped_this = std::move(scoped_this)](Args... args) -> R {
                wrapped_args<Args...> argv(ctx, std::forward<Args>(args)...);
                JSValue result = JS_Call(
                    ctx, scoped_func->get(), scoped_this->get(), argv.size(), argv.data());
                if (JS_IsException(result))
                    throw exception(ctx);
                return detail::unwrap_free<R>(ctx, result);
            };
        }

        template<typename T>
        static T unwrap_tuple(JSContext* ctx, JSValueConst val)
        {
            int64_t length;
            if (!JS_IsArray(val) || JS_GetLength(ctx, val, &length) != 0)
            {
                throw exception(ctx, JS_TYPE_ERROR,
                    "js_traits<%s>::unwrap expects array", qjs_nameof<T>());
            }
            if (length != std::tuple_size_v<T>)
            {
                throw exception(ctx, JS_TYPE_ERROR,
                    "js_traits<%s>::unwrap expected array of length %zu, got %" PRId64,
                    qjs_nameof<T>(), std::tuple_size_v<T>, length);
            }

            return [&]<std::size_t... I>(std::index_sequence<I...>) {
                return T {
                    unwrap_free<std::tuple_element_t<I, T>>(
                        ctx, JS_GetPropertyUint32(ctx, val, I)
                    )...
                };
            }(std::make_index_sequence<std::tuple_size_v<T>>{});
        }

        template<typename T>
        static JSValue wrap_tuple(JSContext* ctx, const T& val) noexcept
        {
            try
            {
                JSValue result = JS_NewArray(ctx);
                [&]<std::size_t... I>(std::index_sequence<I...>) {
                    (JS_SetPropertyUint32(
                        ctx, result, I,
                        js_traits<std::tuple_element_t<I, T>>::wrap(
                            ctx, std::get<I>(val)
                        )
                    ), ...);
                }(std::make_index_sequence<std::tuple_size_v<T>>{});
                return result;
            }
            catch (const exception&)
            {
                return JS_EXCEPTION;
            }
            catch (const std::exception& ex)
            {
                JS_ThrowInternalError(ctx, "%s", ex.what());
                return JS_EXCEPTION;
            }
            catch (...)
            {
                JS_ThrowInternalError(ctx, "Unknown error");
                return JS_EXCEPTION;
            }
        }
    }

    /** JavaScript conversion traits. Describes how to convert type T to/from JSValue. */
    template<typename T>
    struct js_traits
    {
        js_traits() = delete;
        js_traits(const js_traits&) = delete;

        /** Create an object of C++ type T given a context and value.
         *  This function is intentionally not implemented. User should implement this function for their own type.
         */
        static T unwrap(JSContext* ctx, JSValueConst val) = delete;

        /** Create JSValue from an object of type T and context.
         *  This function is intentionally not implemented. User should implement this function for their own type.
         *  @return JSValue which should be freed by the caller, or JS_EXCEPTION in case of error.
         */
        static JSValue wrap(JSContext* ctx, T val) = delete;
    };

    /** Conversion traits for JSValue. */
    template<>
    struct js_traits<JSValue>
    {
        static JSValue unwrap(JSContext* ctx, JSValueConst val) noexcept
        {
            return JS_DupValue(ctx, val);
        }

        static JSValue wrap([[maybe_unused]] JSContext* ctx, JSValue&& val) noexcept
        {
            return val;
        }
    };

    /** Conversion traits for value. */
    template<>
    struct js_traits<value>
    {
        static value unwrap(JSContext* ctx, JSValueConst val);
        static JSValue wrap(JSContext* ctx, value val) noexcept;
    };

    /** Conversion traits for promise. */
    template<>
    struct js_traits<promise>
    {
        static promise unwrap(JSContext* ctx, JSValueConst val);
        static JSValue wrap(JSContext* ctx, promise val) noexcept;
    };

    /** Conversion traits for boolean. */
    template<>
    struct js_traits<bool>
    {
        static bool unwrap(JSContext* ctx, JSValueConst val) noexcept
        {
            return JS_ToBool(ctx, val) > 0;
        }

        static JSValue wrap(JSContext* ctx, bool val) noexcept
        {
            return JS_NewBool(ctx, val);
        }
    };

    /** Conversion traits for void. */
    template<>
    struct js_traits<void>
    {
        static void unwrap(JSContext* ctx, JSValueConst val)
        {
            if (JS_IsException(val))
                throw exception(ctx);
        }

        static JSValue wrap(JSContext* ctx, JSValueConst val)
        {
            throw exception(ctx, JS_TYPE_ERROR, "Can't wrap a void value");
        }
    };

    /** Conversion traits from std::string_view and to detail::jsstring_view. */
    template<>
    struct js_traits<std::string_view>
    {
        static detail::jsstring_view unwrap(JSContext* ctx, JSValueConst val)
        {
            std::size_t length;
            if (const char* data = JS_ToCStringLen(ctx, &length, val))
                return detail::jsstring_view(ctx, data, length);
            else
                throw exception(ctx);
        }

        static JSValue wrap(JSContext* ctx, std::string_view val) noexcept
        {
            return JS_NewStringLen(ctx, val.data(), val.size());
        }
    };

    /** Conversion traits from std::u16string_view and to detail::jsu16string_view. */
    template<>
    struct js_traits<std::u16string_view>
    {
        static detail::jsu16string_view unwrap(JSContext* ctx, JSValueConst val)
        {
            std::size_t length;
            if (const uint16_t* data = JS_ToCStringLenUTF16(ctx, &length, val))
                return detail::jsu16string_view(ctx, data, length);
            else
                throw exception(ctx);
        }

        static JSValue wrap(JSContext* ctx, std::u16string_view val) noexcept
        {
            return JS_NewStringUTF16(ctx, reinterpret_cast<const uint16_t*>(val.data()), val.size());
        }
    };

    /** Conversion traits for std::string.
     *  Slower - prefer std::string_view trait whenever possible.
     */
    template<>
    struct js_traits<std::string>
    {
        static std::string unwrap(JSContext* ctx, JSValueConst val)
        {
            detail::jsstring_view str = js_traits<std::string_view>::unwrap(ctx, val);
            return std::string(str.data(), str.size());
        }

        static JSValue wrap(JSContext* ctx, const std::string& val) noexcept
        {
            return JS_NewStringLen(ctx, val.c_str(), val.size());
        }
    };

    /** Conversion traits for std::u16string.
     *  Slower - prefer std::u16string_view trait whenever possible.
     */
    template<>
    struct js_traits<std::u16string>
    {
        static std::u16string unwrap(JSContext* ctx, JSValueConst val)
        {
            detail::jsu16string_view str = js_traits<std::u16string_view>::unwrap(ctx, val);
            return std::u16string(str.data(), str.size());
        }

        static JSValue wrap(JSContext* ctx, const std::u16string& val) noexcept
        {
            return JS_NewStringUTF16(ctx, reinterpret_cast<const uint16_t*>(val.c_str()), val.size());
        }
    };

    /** Conversion traits for const char*. */
    template<>
    struct js_traits<const char*>
    {
        static detail::jsstring_view unwrap(JSContext* ctx, JSValueConst val)
        {
            return js_traits<std::string_view>::unwrap(ctx, val);
        }

        static JSValue wrap(JSContext* ctx, const char* val) noexcept
        {
            return JS_NewString(ctx, val);
        }
    };

    /** Conversion traits for const char16_t*. */
    template<>
    struct js_traits<const char16_t*>
    {
        static detail::jsu16string_view unwrap(JSContext* ctx, JSValueConst val)
        {
            return js_traits<std::u16string_view>::unwrap(ctx, val);
        }

        static JSValue wrap(JSContext* ctx, const char16_t* val) noexcept
        {
            return JS_NewStringUTF16(ctx,
                reinterpret_cast<const uint16_t*>(val),
                std::char_traits<char16_t>::length(val));
        }
    };

    /** Conversion traits for std::monostate. */
    template<>
    struct js_traits<std::monostate>
    {
        static std::monostate unwrap([[maybe_unused]] JSContext*, [[maybe_unused]] JSValueConst) noexcept
        {
            return {};
        }

        static JSValue wrap([[maybe_unused]] JSContext*, [[maybe_unused]] std::monostate) noexcept
        {
            return JS_NULL;
        }
    };

    /** Conversion traits for integers.
     *  Will be disabled for uint64_t if JS_NAN_BOXING is enabled, since JSValue becomes aliased to it.
     */
    template<std::integral Integer> requires (sizeof(Integer) <= sizeof(int64_t))
#if defined(JS_NAN_BOXING) && JS_NAN_BOXING
        && (!std::same_as<Integer, uint64_t>)
#endif
    struct js_traits<Integer>
    {
        static Integer unwrap(JSContext* ctx, JSValueConst val)
        {
            if constexpr (sizeof(Integer) > sizeof(int32_t))
                return unwrap_integer<JS_ToInt64, int64_t>(ctx, val);
            else if constexpr (std::is_unsigned_v<Integer>)
                return unwrap_integer<JS_ToUint32, uint32_t>(ctx, val);
            else
                return unwrap_integer<JS_ToInt32, int32_t>(ctx, val);
        }

        static JSValue wrap(JSContext* ctx, Integer val)
        {
            if constexpr (sizeof(Integer) > sizeof(int32_t))
                return wrap_integer<JS_NewInt64, int64_t>(ctx, val);
            else if constexpr (std::is_unsigned_v<Integer>)
                return wrap_integer<JS_NewUint32, uint32_t>(ctx, val);
            else
                return wrap_integer<JS_NewInt32, int32_t>(ctx, val);
        }
    private:
        template<auto F, typename R>
        inline static Integer unwrap_integer(JSContext* ctx, JSValueConst val)
        {
            R result;
            if (F(ctx, &result, val) != 0)
                throw exception(ctx);

            if (!std::in_range<Integer>(result))
                throw exception(ctx, JS_RANGE_ERROR, "Could not unwrap integer into %s", qjs_nameof<Integer>());

            return static_cast<Integer>(result);
        }

        template<auto F, typename R>
        inline static JSValue wrap_integer(JSContext* ctx, Integer val)
        {
            if (!std::in_range<R>(val))
                throw exception(ctx, JS_RANGE_ERROR, "Could not wrap integer into %s", qjs_nameof<R>());
            return F(ctx, static_cast<R>(val));
        }
    };

    /** Conversion traits for floating point values. */
    template<std::floating_point Float> requires (sizeof(Float) <= sizeof(double))
    struct js_traits<Float>
    {
        static Float unwrap(JSContext* ctx, JSValueConst val)
        {
            double result;
            if (JS_ToFloat64(ctx, &result, val) != 0)
                throw exception(ctx);
            return static_cast<Float>(result);
        }

        static JSValue wrap(JSContext* ctx, Float val) noexcept
        {
            return JS_NewFloat64(ctx, static_cast<double>(val));
        }
    };

    /** Conversion traits for enums. */
    template<typename Enum> requires std::is_enum_v<Enum>
    struct js_traits<Enum>
    {
        using U = std::underlying_type_t<Enum>;

        static Enum unwrap(JSContext* ctx, JSValueConst val)
        {
            return static_cast<Enum>(js_traits<U>::unwrap(ctx, val));
        }

        static JSValue wrap(JSContext* ctx, Enum val) noexcept
        {
            return js_traits<U>::wrap(ctx, static_cast<U>(val));
        }
    };

    /** Conversion traits for std::pair. */
    template<typename U, typename V>
    struct js_traits<std::pair<U, V>>
    {
        static std::pair<U, V> unwrap(JSContext* ctx, JSValueConst val)
        {
            return detail::unwrap_tuple<std::pair<U, V>>(ctx, val);
        }

        static JSValue wrap(JSContext* ctx, const std::pair<U, V>& val) noexcept
        {
            return detail::wrap_tuple(ctx, val);
        }
    };

    /** Conversion traits for std::tuple. */
    template<typename... Ts>
    struct js_traits<std::tuple<Ts...>>
    {
        static std::tuple<Ts...> unwrap(JSContext* ctx, JSValueConst val)
        {
            return detail::unwrap_tuple<std::tuple<Ts...>>(ctx, val);
        }

        static JSValue wrap(JSContext* ctx, const std::tuple<Ts...>& val) noexcept
        {
            return detail::wrap_tuple(ctx, val);
        }
    };

    /** Conversion traits for std::optional.
     *  Unlike other types, will return nullopt on unwrap failure rather than throw.
     *  Converts nullopt to null.
     */
    template<typename T>
    struct js_traits<std::optional<T>>
    {
        static std::optional<unwrap_result_t<T>> unwrap(JSContext* ctx, JSValueConst val) noexcept
        {
            try
            {
                return js_traits<std::decay_t<T>>::unwrap(ctx, val);
            }
            catch (const exception&)
            {
                return std::nullopt;
            }
        }

        static JSValue wrap(JSContext* ctx, const std::optional<T>& val) noexcept
        {
            if (val.has_value())
                return js_traits<std::decay_t<T>>::wrap(ctx, val.value());
            return JS_NULL;
        }
    };

    /** Conversion traits for std::variant. */
    template<typename... Ts>
    struct js_traits<std::variant<Ts...>>
    {
        static std::variant<Ts...> unwrap(JSContext* ctx, JSValueConst val)
        {
            const auto tag = JS_VALUE_GET_TAG(val);
            switch (tag)
            {
            case JS_TAG_STRING:
                return unwrap_priority<is_string>(ctx, val);
            case JS_TAG_FUNCTION_BYTECODE:
                return unwrap_priority<std::is_function>(ctx, val);
            case JS_TAG_OBJECT:
                if (auto result = unwrap_obj<Ts...>(ctx, val, JS_GetClassID(val)))
                    return result.value();
                if (auto result = unwrap_tagged(ctx, val))
                    return result.value();
                throw exception(ctx, JS_TYPE_ERROR,
                    "Expected type %s, got object with classid %u",
                    qjs_nameof<std::variant<Ts...>>(), JS_GetClassID(val));
            case JS_TAG_INT:
            case JS_TAG_BIG_INT:
                return unwrap_priority<std::is_arithmetic>(ctx, val);
            case JS_TAG_BOOL:
                return unwrap_priority<is_boolean, std::is_arithmetic>(ctx, val);
            }

            if (tag >= JS_TAG_FLOAT64) // any larger tag is FLOAT64 if JS_NAN_BOXING
                return unwrap_priority<std::is_floating_point>(ctx, val);

            throw exception(ctx, JS_TYPE_ERROR,
                "Expected type %s, got tag %d", qjs_nameof<std::variant<Ts...>>(), tag);
        }

        static JSValue wrap(JSContext* ctx, std::variant<Ts...> val) noexcept
        {
            return std::visit([ctx]<typename T>(T&& val) {
                return js_traits<std::decay_t<T>>::wrap(ctx, std::forward<T>(val));
            }, std::move(val));
        }
    private:
        template<typename T>
        using is_boolean = std::is_same<std::decay_t<T>, bool>;

        template<typename T>
        using is_string = std::is_convertible<std::decay_t<T>, std::string_view>;

        template<typename T>
        static bool is_compatible_obj(JSContext* ctx, JSValueConst val, JSClassID class_id) noexcept
        {
            if constexpr (detail::is_specialization_of_v<T, std::shared_ptr>)
            {
                return class_id == js_traits<T>::qjs_class_id;
            }
            else if constexpr (std::is_class_v<T>)
            {
                using shared_traits = js_traits<std::shared_ptr<T>>;
                return shared_traits::is_registered() && class_id == shared_traits::qjs_class_id;
            }
            else
            {
                return false;
            }
        }

        template<typename T>
        static bool is_compatible(JSContext* ctx, JSValueConst val) noexcept
        {
            const auto tag = JS_VALUE_GET_TAG(val);
            switch (tag)
            {
            case JS_TAG_STRING:
                return is_string<T>::value;
            case JS_TAG_FUNCTION_BYTECODE:
                return std::is_function_v<T>;
            case JS_TAG_OBJECT:
                return JS_IsArray(val)
                    ? std::ranges::input_range<T> || detail::is_specialization_of_v<T, std::pair>
                    : is_compatible_obj<T>(ctx, val, JS_GetClassID(val));
            case JS_TAG_INT:
            case JS_TAG_BIG_INT:
                return std::is_arithmetic_v<T>;
            case JS_TAG_BOOL:
                return is_boolean<T>::value || std::is_arithmetic_v<T>;
            }

            if (tag >= JS_TAG_FLOAT64) // any larger tag is FLOAT64 if JS_NAN_BOXING
                return std::is_floating_point_v<T>;
            return false;
        }

        /** Attempt to match common types (integral, floating point, string, etc.) */
        template<template<typename> typename Trait, typename U, typename... Us>
        static std::optional<std::variant<Ts...>> unwrap_impl(JSContext* ctx, JSValueConst val)
        {
            if constexpr (Trait<U>::value)
                return js_traits<std::decay_t<U>>::unwrap(ctx, val);
            else if constexpr (sizeof...(Us) > 0)
                return unwrap_impl<Trait, Us...>(ctx, val);
            else
                return std::nullopt;
        }

        /** Attempt to match class ID with type */
        template<typename U, typename... Us>
        static std::optional<std::variant<Ts...>> unwrap_obj(JSContext* ctx, JSValueConst val, JSClassID class_id)
        {
            using dec = std::decay_t<U>;
            if constexpr (detail::is_specialization_of_v<dec, std::shared_ptr>)
            {
                if (class_id == js_traits<dec>::qjs_class_id)
                    return js_traits<dec>::unwrap(ctx, val);
            }
            else if constexpr (detail::is_specialization_of_v<dec, std::variant>)
            {
                if (auto opt = js_traits<std::optional<U>>::unwrap(ctx, val))
                    return opt.value();
            }
            else if constexpr (std::ranges::input_range<U>)
            {
                bool ok{};
                using Value = std::ranges::range_value_t<U>;

                if constexpr (detail::is_specialization_of_v<Value, std::pair>)
                {
                    // Not a "proper reading" here, unlike in the other block.
                    // Doing so would require getting object properties, which is way too slow.
                    ok = JS_IsObject(val);
                }
                else if (JS_IsArray(val))
                {
                    JSValue first = JS_GetPropertyUint32(ctx, val, 0);
                    ok = is_compatible<std::decay_t<Value>>(ctx, first);
                    JS_FreeValue(ctx, first);
                }

                if (ok)
                    return js_traits<dec>::unwrap(ctx, val);
            }
            else if constexpr (detail::is_specialization_of_v<dec, std::pair>)
            {
                if (JS_IsArray(val))
                {
                    JSValue first = JS_GetPropertyUint32(ctx, val, 0);
                    JSValue second = JS_GetPropertyUint32(ctx, val, 1);
                    bool ok =
                        is_compatible<std::decay_t<typename U::first_type>>(ctx, first) &&
                        is_compatible<std::decay_t<typename U::second_type>>(ctx, second);
                    JS_FreeValue(ctx, first);
                    JS_FreeValue(ctx, second);
                    if (ok)
                        return js_traits<U>::unwrap(ctx, val);
                }
            }
            else if constexpr (std::is_class_v<U> && has_js_traits<U>)
            {
                if (is_compatible_obj<dec>(ctx, val, class_id))
                    return js_traits<dec>::unwrap(ctx, val);
            }

            if constexpr (sizeof...(Us) > 0)
                return unwrap_obj<Us...>(ctx, val, class_id);
            else
                return std::nullopt;
        }

        /** Attempt to cast to types satisfying traits, ordered in terms of priority */
        template<template<typename> typename Trait, template<typename> typename... Traits>
        static std::variant<Ts...> unwrap_priority(JSContext* ctx, JSValueConst val)
        {
            if (auto result = unwrap_impl<Trait, Ts...>(ctx, val))
                return result.value();

            if constexpr (sizeof...(Traits) > 0)
                return unwrap_priority<Traits...>(ctx, val);
            else
                throw exception(ctx, JS_TYPE_ERROR, "Expected type %s", qjs_nameof<std::variant<Ts...>>());
        }

        static std::optional<std::variant<Ts...>> unwrap_tagged(JSContext* ctx, JSValueConst val)
        {
            using unwrap_fn_t = std::variant<Ts...>(*)(JSContext*, JSValueConst);
            static constexpr std::array entries = {
                std::make_pair(
                    qjs_nameof<Ts>(),
                    unwrap_fn_t([](JSContext* ctx, JSValueConst val) -> std::variant<Ts...> {
                        return js_traits<std::decay_t<Ts>>::unwrap(ctx, val);
                    })
                )...
            };

            detail::scoped_jsvalue typeVal(ctx, JS_GetPropertyStr(ctx, val, "$type"));
            if (!JS_IsString(typeVal.get()))
                return std::nullopt;

            scoped_value<const char*, JS_FreeCString> typeName(ctx, JS_ToCString(ctx, typeVal.get()));
            if (!typeName || typeName.get()[0] == '\0')
                return std::nullopt;

            for (const auto& [name, unwrapper] : entries)
                if (strcmp(name, typeName.get()) == 0)
                    return unwrapper(ctx, val);

            throw exception(ctx, JS_TYPE_ERROR,
                "Tagged type '%s' given, but was not found in %s",
                typeName.get(), qjs_nameof<std::variant<Ts...>>());
        }
    };

    /** Conversion traits for unmapped containers <-> JS arrays. */
    template<std::ranges::input_range Range>
        requires (!detail::mapped_range<Range>)
    struct js_traits<Range>
    {
        using value_type = std::ranges::range_value_t<Range>;

        static Range unwrap(JSContext* ctx, JSValueConst val)
        {
            int64_t length;
            if (!JS_IsArray(val) || JS_GetLength(ctx, val, &length) != 0)
                throw exception(ctx, JS_TYPE_ERROR, "js_traits<%s>::unwrap expects array", qjs_nameof<Range>());

            return detail::make_from_range<Range>(
                std::views::iota(static_cast<int64_t>(0), length)
                | std::views::transform([&](int64_t i) {
                    return detail::unwrap_free<value_type>(ctx, JS_GetPropertyInt64(ctx, val, i));
                  })
                | std::views::common);
        }

        static JSValue wrap(JSContext* ctx, const Range& val)
        {
            JSValue result = JS_NewArray(ctx);
            for (int64_t i = 0; i < std::ranges::size(val); ++i)
                JS_SetPropertyInt64(ctx, result, i, js_traits<std::decay_t<value_type>>::wrap(ctx, val[i]));
            return result;
        }
    };

    /** Conversion traits for mapped containers <-> JS objects. */
    template<detail::mapped_range Range>
    struct js_traits<Range>
    {
        using key_type = typename Range::key_type;
        using mapped_type = typename Range::mapped_type;

        static Range unwrap(JSContext* ctx, JSValueConst val)
        {
            return detail::make_from_range<Range>(
                detail::get_property_entries<key_type, mapped_type>(ctx, val));
        }

        static JSValue wrap(JSContext* ctx, const Range& val)
        {
            JSValue result = JS_NewObject(ctx);

            for (auto it = std::ranges::begin(val); it != std::ranges::end(val); ++it)
            {
                JSValue wrapped = js_traits<std::decay_t<mapped_type>>::wrap(ctx, it->second);
                property_traits<key_type>::set(ctx, result, it->first, wrapped);
            }

            return result;
        }
    };

    /** Conversion traits for general functions. */
    template<detail::any_invocable Function>
    struct js_traits<Function>
    {
        using stdfunc_type = std::function<typename function_traits<Function>::function_type>;

        static stdfunc_type unwrap(JSContext* ctx, JSValueConst val)
        {
            return js_traits<stdfunc_type>::unwrap(ctx, val);
        }

        template<typename Functor>
        static JSValue wrap(JSContext* ctx, Functor&& functor)
        {
            return js_traits<stdfunc_type>::wrap(ctx, std::forward<Functor>(functor));
        }
    };

    /** Conversion traits for std::function. */
    template<typename R, typename... Args>
    struct js_traits<std::function<R(Args...)>>
    {
        static std::function<R(Args...)> unwrap(JSContext* ctx, JSValueConst val)
        {
            if (JS_IsNull(val) || JS_IsUndefined(val))
                return {};
            return detail::unwrap_function<R, Args...>(ctx, val);
        }

        template<typename Functor> requires std::is_invocable_r_v<R, Functor, Args...>
        static JSValue wrap(JSContext* ctx, Functor&& functor)
        {
            return detail::make_functor_closure<Functor, false>(
                std::forward<Functor>(functor), ctx, qjs_nameof<R(Args...)>());
        }
    };

    /** Conversion traits for fwrapper. */
    template<detail::any_invocable Function, bool PassThis>
    struct js_traits<fwrapper<Function, PassThis>>
    {
        static fwrapper<Function, PassThis> unwrap(JSContext* ctx, JSValueConst val)
        {
            throw exception(ctx, JS_TYPE_ERROR, "Can't unwrap fwrapper");
        }

        static JSValue wrap(JSContext* ctx, fwrapper<Function, PassThis> val) noexcept
        {
            return detail::make_functor_closure<Function, PassThis>(
                std::move(val.function), ctx, val.name);
        }
    };

    /** Conversion traits for ctor_wrapper. */
    template<typename T, typename... Args> requires std::constructible_from<T, Args...>
    struct js_traits<ctor_wrapper<T, Args...>>
    {
        static ctor_wrapper<T, Args...> unwrap(JSContext* ctx, JSValueConst val)
        {
            throw exception(ctx, JS_TYPE_ERROR, "Can't wrap ctor_wrapper");
        }

        static JSValue wrap(JSContext* ctx, ctor_wrapper<T, Args...> val) noexcept
        {
            return JS_NewCFunction2(ctx, [](JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) -> JSValue {
                JSValue proto = JS_GetPropertyStr(ctx, this_val, "prototype");
                if (JS_IsException(proto))
                    return proto;

                if (!js_traits<std::shared_ptr<T>>::is_registered())
                    js_traits<std::shared_ptr<T>>::register_class(ctx);

                JSValue jsobj = JS_NewObjectProtoClass(ctx, proto, js_traits<std::shared_ptr<T>>::qjs_class_id);
                JS_FreeValue(ctx, proto);
                if (JS_IsException(jsobj))
                    return jsobj;

                try
                {
                    std::shared_ptr<T> ptr = std::apply(std::make_shared<T, Args...>, detail::unwrap_args<std::tuple<Args...>>(ctx, argc, argv));
                    JS_SetOpaque(jsobj, new std::shared_ptr<T>(std::move(ptr)));
                    return jsobj;
                }
                catch (const exception&)
                {
                    JS_FreeValue(ctx, jsobj);
                    return JS_EXCEPTION;
                }
                catch (const std::exception& ex)
                {
                    JS_FreeValue(ctx, jsobj);
                    JS_ThrowInternalError(ctx, "%s", ex.what());
                    return JS_EXCEPTION;
                }
                catch (...)
                {
                    JS_FreeValue(ctx, jsobj);
                    JS_ThrowInternalError(ctx, "Unknown error");
                    return JS_EXCEPTION;
                }
            }, val.name, sizeof...(Args), JS_CFUNC_constructor, 0);
        }
    };

    /** Conversion traits for std::shared_ptr<T>. Empty shared_ptr corresponds to JS_NULL.
     *  T should be registered to a context before conversions.
     */
    template<typename T>
    struct js_traits<std::shared_ptr<T>>
    {
        /// Registered class id in QuickJS.
        inline static JSClassID qjs_class_id = 0;

        /// Signature of the function to obtain the std::shared_ptr from the JSValue.
        using ptr_cast_fcn_t = std::function<std::shared_ptr<T>(JSContext*, JSValueConst)>;

        /// Used by registerDerivedClass to register new derived classes with this class' base type.
        inline static std::function<void(JSClassID, ptr_cast_fcn_t)> register_with_base;

        /// Mapping between derived class' JSClassID and function to obtain the std::shared_ptr from the JSValue.
        inline static std::unordered_map<JSClassID, ptr_cast_fcn_t> ptr_cast_fcn_map;

        /** Check if the type has been assigned a class ID. */
        static bool is_registered()
        {
            return qjs_class_id != 0;
        }

        /** Check if the type has been registered with the given runtime. */
        static bool is_registered(JSRuntime* rt)
        {
            return is_registered() && JS_IsRegisteredClass(rt, qjs_class_id);
        }

        /** Check if the type has a prototype in the given context. */
        static bool is_registered(JSContext* ctx)
        {
            if (!is_registered(JS_GetRuntime(ctx)))
                return false;

            JSValue proto = JS_GetClassProto(ctx, qjs_class_id);
            bool has_proto = !JS_IsUndefined(proto);
            JS_FreeValue(ctx, proto);
            return has_proto;
        }

        /** Register a class as a derived class.
         *
         *  @tparam D Type of the derived class.
         *  @param derived_class_id Class ID of the derived class.
         *  @param ptr_cast_fcn Function to obtain a std::shared_ptr from the JSValue.
         */
        template<typename D> requires (std::derived_from<D, T> && !std::same_as<D, T>)
        static void register_derived_class(JSClassID derived_class_id, ptr_cast_fcn_t ptr_cast_fcn)
        {
            using derived_ptr_cast_fcn_t = typename js_traits<std::shared_ptr<D>>::ptr_cast_fcn_t;

            // Register how to obtain the std::shared_ptr from the derived class.
            ptr_cast_fcn_map[derived_class_id] = ptr_cast_fcn;

            // Propagate the registration to our base class (if any).
            if (register_with_base)
                register_with_base(derived_class_id, ptr_cast_fcn);

            // Instrument the derived class so that it can propagate new derived classes to us.
            auto old_register_with_base = js_traits<std::shared_ptr<D>>::register_with_base;
            js_traits<std::shared_ptr<D>>::register_with_base =
                [old_register_with_base = std::move(old_register_with_base)]
                (JSClassID derived_class_id, derived_ptr_cast_fcn_t derived_ptr_cast_fcn) {
                    if (old_register_with_base)
                        old_register_with_base(derived_class_id, derived_ptr_cast_fcn);
                    register_derived_class<D>(derived_class_id, [derived_cast_fcn = std::move(derived_ptr_cast_fcn)](JSContext* ctx, JSValueConst v) {
                        return std::shared_ptr<T>(derived_cast_fcn(ctx, v));
                    });
                };
        }

        template <typename B> requires std::same_as<B, T> || std::is_void_v<B>
        static void ensure_can_cast_to_base(JSContext*) { }

        template <typename B>
            requires (!std::same_as<B, T> && std::derived_from<T, B>)
        static void ensure_can_cast_to_base(JSContext* ctx)
        {
            if (!is_registered())
                JS_NewClassID(JS_GetRuntime(ctx), &qjs_class_id);
            js_traits<std::shared_ptr<B>>::template register_derived_class<T>(qjs_class_id, unwrap);
        }

        template <auto M>
        static void ensure_can_cast_to_base(JSContext* ctx)
        {
            ensure_can_cast_to_base<detail::class_from_member_pointer_t<decltype(M)>>(ctx);
        }

        /** Stores offsets to qjs::value members of T.
         *  These values should be marked by class_registrar::mark for QuickJS garbage collector
         *  so that the cycle removal algorithm can find the other objects referenced by this object.
         */
        static inline std::vector<value T::*> mark_offsets;

        /** Register class in QuickJS context.
         *
         *  @param ctx QuickJS context
         *  @param name Class name
         *  @param proto Class prototype or JS_NULL
         *  @param call Pointer to QuickJS call function. See QuickJS documentation for more info.
         *  @param exotic Pointer to QuickJS exotic methods. See QuickJS documentation for more info.
         *  @throws exception
         */
        static void register_class(
            JSContext* ctx, const char* name = qjs_short_nameof<T>(), JSValue proto = JS_NULL,
            JSClassCall* call = nullptr, JSClassExoticMethods* exotic = nullptr)
        {
            JSRuntime* rt = JS_GetRuntime(ctx);
            if (!is_registered())
                JS_NewClassID(rt, &qjs_class_id);

            if (!is_registered(rt))
            {
                JSClassGCMark* marker{};
                if (!mark_offsets.empty())
                {
                    marker = [](JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
                        auto pptr = static_cast<std::shared_ptr<T>*>(JS_GetOpaque(val, qjs_class_id));
                        const T* ptr = pptr->get();
                        for (value T::* member : mark_offsets)
                            JS_MarkValue(rt, (*ptr.*member).v, mark_func);
                    };
                }

                JSClassDef class_def {
                    .class_name = name,
                    .finalizer = [](JSRuntime* rt, JSValue val) noexcept {
                        delete static_cast<std::shared_ptr<T>*>(JS_GetOpaque(val, qjs_class_id));
                    },
                    .gc_mark = marker,
                    .call = call,
                    .exotic = exotic
                };

                if (JS_NewClass(rt, qjs_class_id, &class_def) < 0)
                    throw exception(ctx, JS_INTERNAL_ERROR, "Could not register %s", name);
            }

            JS_SetClassProto(ctx, qjs_class_id, proto);
        }

        static std::shared_ptr<T> unwrap(JSContext* ctx, JSValueConst val)
        {
            std::shared_ptr<T> ptr;
            if (JS_IsNull(val))
                return ptr;

            JSClassID class_id = JS_GetClassID(val);
            if (class_id == qjs_class_id) // of class T
            {
                ptr = *static_cast<std::shared_ptr<T>*>(JS_GetOpaque2(ctx, val, class_id));
            }
            else if (ptr_cast_fcn_map.count(class_id)) // of a class derived from T
            {
                ptr = ptr_cast_fcn_map[class_id](ctx, val);
            }
            else // none of the above
            {
                throw exception(ctx, JS_TYPE_ERROR,
                    "Expected type %s, got object with class ID %u", qjs_nameof<T>(), class_id);
            }

            if (!ptr)
                throw exception(ctx, JS_INTERNAL_ERROR, "Object's opaque pointer is null");

            return ptr;
        }

        /** Create a JSValue from std::shared_ptr<T>.
         *  Creates an object with class if #qjs_class_id and sets its opaque pointer to a new copy of #ptr.
         */
        static JSValue wrap(JSContext* ctx, std::shared_ptr<T> val)
        {
            if (!val)
                return JS_NULL;
            if (!is_registered())
                register_class(ctx);

            JSValue jsobj = JS_NewObjectClass(ctx, qjs_class_id);
            if (!JS_IsException(jsobj))
                JS_SetOpaque(jsobj, new std::shared_ptr<T>(std::move(val)));

            return jsobj;
        }
    };

    /** Conversion traits for non-owning pointers to class T. nullptr corresponds to JS_NULL. */
    template<typename T> requires std::is_class_v<T>
    struct js_traits<T*>
    {
        static T* unwrap(JSContext* ctx, JSValueConst val)
        {
            if (JS_IsNull(val))
                return nullptr;
            return js_traits<std::shared_ptr<T>>::unwrap(ctx, val).get();
        }

        static JSValue wrap(JSContext* ctx, T* val)
        {
            if (!val)
                return JS_NULL;
            if (!js_traits<std::shared_ptr<T>>::is_registered())
                js_traits<std::shared_ptr<T>>::register_class(ctx);

            JSValue jsobj = JS_NewObjectClass(ctx, js_traits<std::shared_ptr<T>>::qjs_class_id);
            if (JS_IsException(jsobj))
                return jsobj;

            // empty deleter since we don't own val
            auto pptr = new std::shared_ptr<T>(val, [](T*) {});
            JS_SetOpaque(jsobj, pptr);
            return jsobj;
        }
    };
}
