#pragma once
#include "js_traits.h"
#include "property_traits.h"
#include <cassert>

namespace qjs
{
    namespace detail
    {
        template<typename Key>
        struct property_proxy
        {
            JSContext* ctx;
            Key key;
            JSValue this_obj;

            ~property_proxy() noexcept { JS_FreeValue(ctx, this_obj); }

            /** Conversion helper function. */
            template<typename T>
            T as() const
            {
                return unwrap_free<T>(
                    ctx, property_traits<std::decay_t<Key>>::get(ctx, this_obj, key));
            }

            /** Implicit converion to value. */
            operator value() const; // defined later due to ::value being incomplete at this point

            template<has_js_traits T>
            property_proxy& operator=(T&& val)
            {
                property_traits<std::decay_t<Key>>::set(ctx, this_obj, key,
                    js_traits<std::decay_t<T>>::wrap(ctx, std::forward<T>(val)));
                return *this;
            }

            // ensure C strings are decayed with overload
            property_proxy& operator=(const char* s)
            {
                property_traits<std::decay_t<Key>>::set(
                    ctx, this_obj, key, js_traits<const char*>::wrap(ctx, s));
                return *this;
            }

            template<typename Key2>
            property_proxy<Key2> operator[](Key2 key2) const
            {
                return { ctx, std::move(key2), as<JSValue>() };
            }

            /** Forwarded value functions, where applicable. */
            template<typename Key2, typename Value>
            std::unordered_map<Key2, Value> properties() const
            {
                return as<value>().template properties<Key2, Value>();
            }

            template<typename Key2, typename Value, template<typename> typename Container = std::vector>
            Container<std::pair<Key2, Value>> property_entries() const
            {
                return as<value>().template property_entries<Key2, Value, Container>();
            }

            std::string to_json() const { return as<value>().to_json(); }
            std::string to_json(const value& replacer) const { return as<value>().to_json(replacer); }
            std::string to_json(const value& replacer, const value& space) const { return as<value>().to_json(replacer, space); }

            // defined later due to ::value being incomplete at this point
            value eval_this(std::string_view buffer, const char* filename = "<evalThis>", int flags = 0) const;

            template<typename F, typename... Args>
            void invoke_then(F&& callback, Args&&... args) const
            {
                return as<value>().invoke_then(std::forward<F>(callback), std::forward<Args>(args)...);
            }

            template<typename... Args>
            void invoke(Args&&... args) const
            {
                return as<value>().invoke(std::forward<Args>(args)...);
            }

            template<typename F, typename... Args>
            void invoke_member_then(F&& callback, const char* name, Args&&... args) const
            {
                return as<value>().invoke_member_then(
                    std::forward<F>(callback), name, std::forward<Args>(args)...);
            }

            template<typename... Args>
            void invoke_member(const char* name, Args&&... args) const
            {
                return as<value>().invoke_member(name, std::forward<Args>(args)...);
            }
        };

        /** Creates getters/setters for a class member variable to be used with the JavaScript runtime. */
        template <auto M>
        struct get_set {};

        // M -  member object
        template <class T, typename R, R T::*M>
        struct get_set<M>
        {
            inline static constexpr bool is_const_v = std::is_const_v<R>;
            static const R& get(const std::shared_ptr<T>& ptr) { return *ptr.*M; }
            static R& set(std::shared_ptr<T> ptr, R value) { return *ptr.*M = std::move(value); }
        };

        // M - static member object
        template <typename R, R *M>
        struct get_set<M>
        {
            inline static constexpr bool is_const_v = std::is_const_v<R>;
            static const R& get(bool) { return *M; }
            static R& set(bool, R value) { return *M = std::move(value); }
        };
    }

    /** JSValue with RAAI semantics.
     *  A wrapper over (JSContext* ctx, JSValue v).
     *  Calls JS_FreeValue(ctx, v) on destruction. Can be copied and moved.
     *  A JSValue can be released by either JSValue x = std::move(value); or JSValue x = value.release(), then the qjs::value becomes invalid and FreeValue won't be called
     *  Can be converted to C++ type, for example: auto string = value.as<std::string>(); qjs::exception would be thrown on error
     *  Properties can be accessed (read/write): value["property1"] = 1; value[2] = "2";
     */
    class value
    {
    public:
        JSContext* ctx;
        JSValue v;

        value() : ctx(nullptr), v(JS_UNDEFINED) {}

        /** Creates a JS value converted from a C++ object. context::new_value is preferred. */
        template<has_js_traits T> requires (!std::same_as<std::decay_t<T>, JSValue>)
        value(JSContext* ctx, T&& val)
            : ctx(ctx), v(js_traits<std::decay_t<T>>::wrap(ctx, std::forward<T>(val)))
        {
            if (is_exception())
                throw exception(ctx);
        }

        explicit value(JSValue&& val) noexcept
            : ctx(nullptr), v(std::move(val)) {}

        value(JSContext* ctx, JSValue&& val)
            : ctx(ctx), v(std::move(val))
        {
            if (is_exception())
                throw exception(ctx);
        }

        value(const value& val) noexcept
        {
            ctx = val.ctx;
            v = JS_DupValue(ctx, val.v);
        }

        value(value&& val) noexcept
            : ctx(val.ctx), v(val.v)
        {
            val.ctx = nullptr;
            val.v = JS_UNDEFINED;
        }

        ~value() noexcept
        {
            if (ctx && JS_VALUE_GET_TAG(v) != JS_TAG_MODULE)
                JS_FreeValue(ctx, v);
        }

        value& operator=(value val) noexcept
        {
            std::swap(ctx, val.ctx);
            std::swap(v, val.v);
            return *this;
        }

        bool operator==(JSValueConst other) const noexcept
        {
            return JS_VALUE_GET_TAG(v) == JS_VALUE_GET_TAG(other) &&
                   JS_VALUE_GET_PTR(v) == JS_VALUE_GET_PTR(other);
        }

        bool operator!=(JSValueConst other) const noexcept
        {
            return !((*this) == other);
        }

        bool operator==(const value& val) const noexcept { return (*this == val.v); }
        bool operator!=(const value& val) const noexcept { return !((*this) == val); }

        /** Conversion helper function.
         *  @tparam T Type to convert to.
         *  @return Type returned by js_traits<std::decay_t<T>>::unwrap that should be implicitly convertible to T.
         */
        template<has_js_traits T>
        auto as() const { return js_traits<std::decay_t<T>>::unwrap(ctx, v); }

        JSValue release() noexcept
        {
            ctx = nullptr;
            return v;
        }

        /** Implicit conversion to JSValue (rvalue only). Example: JSValue v = std::move(value); */
        operator JSValue()&& noexcept { return release(); }

        /** Access JS properties. Returns proxy type which is implicitly convertible to this type. */
        template<has_property_traits Key>
        detail::property_proxy<Key> operator[](Key key) const
        {
            assert(ctx && "Trying to access properties of value with no context");
            return { ctx, std::move(key), JS_DupValue(ctx, v) };
        }

        /**
         * @return A std::optional containing the unwrapped value of the property
         *         identified by the given key, or std::nullopt if this value is nullish,
         *         has no context, or the property is undefined.
         */
        template<typename T, has_property_traits Key>
        std::optional<unwrap_result_t<T>> lookup(Key key) const
        {
            return detail::lookup<T>(ctx, v, std::move(key));
        }

        /** Variant of lookup which returns a default-initialized unwrap_result_t<T> on failure.
         *  unwrap_result_t<T> must be default-initializable.
         */
        template<typename T, has_property_traits Key>
            requires std::default_initializable<unwrap_result_t<T>>
        unwrap_result_t<T> lookup_or_default(Key key) const
        {
            return detail::lookup_or_default<T>(ctx, v, std::move(key));
        }

        /** Variant of lookup which returns the given default value on failure. */
        template<typename T, has_property_traits Key>
        unwrap_result_t<T> lookup_or_default(Key key, unwrap_result_t<T> default_value) const
        {
            return detail::lookup_or_default<T>(ctx, v, std::move(key), std::move(default_value));
        }

        template<typename Key, typename Value>
        std::unordered_map<Key, Value> properties() const
        {
            return detail::get_property_entries<Key, Value, std::unordered_map>(ctx, v);
        }

        template<typename Key, typename Value, template<typename> typename Container = std::vector>
        Container<std::pair<Key, Value>> property_entries() const
        {
            return detail::get_property_entries<Key, Value, Container>(ctx, v);
        }

        // add_getter_setter<&T::get_member, &T::set_member>("member");
        template<auto FGet, auto FSet>
        value& add_getter_setter(const char* name)
        {
            JSAtom prop = JS_NewAtom(ctx, name);
            using fgetter = fwrapper<decltype(FGet), true>;
            using fsetter = fwrapper<decltype(FSet), true>;
            int ret = JS_DefinePropertyGetSet(ctx, v, prop,
                js_traits<fgetter>::wrap(ctx, fgetter { FGet, name }),
                js_traits<fsetter>::wrap(ctx, fsetter { FSet, name }),
                JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE | JS_PROP_ENUMERABLE);
            JS_FreeAtom(ctx, prop);
            if (ret < 0)
                throw exception(ctx);
            return *this;
        }

        // add_getter<&T::get_member>("member");
        template<auto FGet>
        value& add_getter(const char* name)
        {
            JSAtom prop = JS_NewAtom(ctx, name);
            using fgetter = fwrapper<decltype(FGet), true>;
            int ret = JS_DefinePropertyGetSet(ctx, v, prop,
                js_traits<fgetter>::wrap(ctx, fgetter { FGet, name }),
                JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
            JS_FreeAtom(ctx, prop);
            if (ret < 0)
                throw exception(ctx);
            return *this;
        }

        // add<&T::member>("member"); OR add<&T::static_member>("static_member");
        template<auto M> requires (std::is_member_pointer_v<decltype(M)> || std::is_pointer_v<decltype(M)>)
        value& add_member(const char* name = nullptr)
        {
            if (!name || name[0] == '\0')
            {
                if constexpr (std::is_member_pointer_v<decltype(M)>)
                    name = qjs_nameof_member<M>();
                else
                    name = qjs_nameof_pointer<M>();
            }

            constexpr bool is_membfunc = std::is_member_function_pointer_v<decltype(M)>;
            if constexpr (std::is_function_v<std::remove_pointer_t<decltype(M)>> || is_membfunc)
            {
                (*this)[name] = fwrapper<decltype(M), is_membfunc> { M, name };
                return *this;
            }
            else if constexpr (std::is_object_v<decltype(M)>)
            {
                using GetSet = detail::get_set<M>;
                if constexpr (GetSet::is_const_v)
                    return add_getter<GetSet::get>(name);
                else
                    return add_getter_setter<GetSet::get, GetSet::set>(name);
            }
        }

        std::string to_json(const value& replacer = {}, const value& space = {}) const
        {
            assert(ctx);
            assert(!replacer.ctx || ctx == replacer.ctx);
            assert(!space.ctx || ctx == space.ctx);
            return detail::unwrap_free<std::string>(ctx, JS_JSONStringify(ctx, v, replacer.v, space.v));
        }

        /** Same as context::eval() but with this value as 'this'. */
        value eval_this(std::string_view buffer, const char* filename = "<evalThis>", int flags = 0) const
        {
            assert(buffer.data()[buffer.size()] == '\0' && "eval buffer is not null-terminated"); // JS_Eval requirement
            assert(ctx);
            return value(ctx, JS_EvalThis(ctx, v, buffer.data(), buffer.size(), filename, flags));
        }

        /**
         *  "Invokes" a stored Promise, async function, or regular function,
         *  forwarding the result, if any, to the given callback.
         *
         *  1. If the value is a Promise:
         *      - If pending: registers a '.then' handler which invokes the callback with the result.
         *      - If fulfilled: immediately invokes the callback with the result.
         *      - If rejected: throws a qjs::exception with the resultant error.
         *
         *  2. If the value is an async function:
         *      - It is initially invoked with the provided arguments.
         *      - The resulting Promise is handled as in (1).
         *
         *  3. If the value is a regular function:
         *      - It is invoked normally, with the result being forwarded to the callback.
         *
         *  4. Otherwise:
         *      - Throws a qjs::exception with a type error.
         *
         *  @param callback Function called when a result is available.
         *  @param args Arguments forwarded to a stored async or regular function.
         */
        template<typename F, typename... Args>
        void invoke_then(F&& callback, Args&&... args) const
        {
            if constexpr (function_traits<F>::arity > 0)
            {
                return invoke_then_impl<typename function_traits<F>::template arg<0>>(
                    std::forward<F>(callback), v, JS_UNDEFINED, std::forward<Args>(args)...);
            }
            else
            {
                return invoke_then_impl<void>(
                    std::forward<F>(callback), v, JS_UNDEFINED, std::forward<Args>(args)...);
            }
        }

        /** Basically invoke_then, but with no callback. */
        template<typename... Args>
        void invoke(Args&&... args) const
        {
            return invoke_then_impl<void>([] {}, v, JS_UNDEFINED, std::forward<Args>(args)...);
        }

        /** Invoke a member function of this value with the given arguments and callback. */
        template<typename F, typename... Args>
        void invoke_member_then(F&& callback, const char* name, Args&&... args) const
        {
            value member = (*this)[name];
            if constexpr (function_traits<F>::arity > 0)
            {
                return invoke_then_impl<typename function_traits<F>::template arg<0>>(
                    std::forward<F>(callback), member.v, v, std::forward<Args>(args)...);
            }
            else
            {
                return invoke_then_impl<void>(
                    std::forward<F>(callback), member.v, v, std::forward<Args>(args)...);
            }
        }

        /** Basically invoke_member_then, but with no callback. */
        template<typename... Args>
        void invoke_member(const char* name, Args&&... args) const
        {
            value member = (*this)[name];
            return invoke_then_impl<void>([] {}, member.v, v, std::forward<Args>(args)...);
        }

        // type checking functions
        bool is_number() const { return JS_IsNumber(v); }
        bool is_bigint() const { return JS_IsBigInt(v); }
        bool is_bool() const { return JS_IsBool(v); }
        bool is_null() const { return JS_IsNull(v); }
        bool is_undefined() const { return JS_IsUndefined(v); }
        bool is_nullish() const { return is_null() || is_undefined(); }
        bool is_exception() const { return JS_IsException(v); }
        bool is_uninitialized() const { return JS_IsUninitialized(v); }
        bool is_string() const { return JS_IsString(v); }
        bool is_symbol() const { return JS_IsSymbol(v); }
        bool is_object() const { return JS_IsObject(v); }
        bool is_module() const { return JS_IsModule(v); }
        bool is_error() const { return JS_IsError(v); }
        bool is_uncatchable_error() const { return JS_IsUncatchableError(v); }
        bool is_function() const { return JS_IsFunction(ctx, v); }
        bool is_async_function() const { return JS_IsAsyncFunction(v); }
        bool is_constructor() const { return JS_IsConstructor(ctx, v); }
        bool is_regexp() const { return JS_IsRegExp(v); }
        bool is_map() const { return JS_IsMap(v); }
        bool is_set() const { return JS_IsSet(v); }
        bool is_weakref() const { return JS_IsWeakRef(v); }
        bool is_weakset() const { return JS_IsWeakSet(v); }
        bool is_weakmap() const { return JS_IsWeakMap(v); }
        bool is_dataview() const { return JS_IsDataView(v); }
        bool is_array() const { return JS_IsArray(v); }
        bool is_proxy() const { return JS_IsProxy(v); }
        bool is_date() const { return JS_IsDate(v); }
        bool is_arraybuffer() const { return JS_IsArrayBuffer(v); }
        bool is_promise() const { return JS_IsPromise(v); }
    private:
        template<typename R, typename F, typename... Args>
            requires
                (std::is_void_v<R> && std::invocable<F>) ||
                (!std::is_void_v<R> && std::invocable<F, std::remove_cvref_t<R>>)
        void invoke_then_impl(F&& callback, JSValue func_obj, JSValue this_obj, Args&&... args) const
        {
            JSPromiseStateEnum promiseState = JS_PromiseState(ctx, func_obj);
            if (promiseState == JS_PROMISE_PENDING)
            {
                handle_pending_promise<R>(std::forward<F>(callback), ctx, func_obj);
            }
            else if (promiseState == JS_PROMISE_FULFILLED)
            {
                if constexpr (std::is_void_v<R>)
                {
                    std::forward<F>(callback)();
                }
                else
                {
                    std::forward<F>(callback)(
                        detail::unwrap_free<std::remove_cvref_t<R>>(
                            ctx, JS_PromiseResult(ctx, func_obj)));
                }
            }
            else if (promiseState == JS_PROMISE_REJECTED)
            {
                JS_Throw(ctx, JS_PromiseResult(ctx, func_obj));
                throw exception(ctx);
            }
            else if (JS_IsAsyncFunction(func_obj))
            {
                // async functions will return a pending promise that we can immediately handle
                auto func = detail::unwrap_function<value, Args...>(ctx, func_obj, this_obj);
                value promise = func(std::forward<Args>(args)...);
                handle_pending_promise<R>(std::forward<F>(callback), ctx, promise.v);
            }
            else if (JS_IsFunction(ctx, func_obj))
            {
                auto func = detail::unwrap_function<std::remove_cvref_t<R>, Args...>(ctx, func_obj, this_obj);
                if constexpr (std::is_void_v<R>)
                {
                    func(std::forward<Args>(args)...);
                    std::forward<F>(callback)();
                }
                else
                {
                    std::forward<F>(callback)(func(std::forward<Args>(args)...));
                }
            }
            else
            {
                throw exception(ctx, JS_TYPE_ERROR, "Value is not callable");
            }
        }

        template<typename R, typename F>
        static void handle_pending_promise(F&& callback, JSContext* ctx, JSValueConst v)
        {
            auto cbptr = new std::decay_t<F>(std::forward<F>(callback));

            JSCClosure* closure = [](JSContext* ctx, JSValueConst, int, JSValueConst* argv, int, void* opaque) {
                if (auto cb = static_cast<std::decay_t<F>*>(opaque))
                {
                    if constexpr (std::is_void_v<R>)
                        (std::move(*cb))();
                    else
                        (std::move(*cb))(js_traits<std::decay_t<R>>::unwrap(ctx, argv[0]));
                }
                return JS_NULL;
            };

            JSCClosureFinalizerFunc* finalizer = [](void* p) {
                delete static_cast<std::decay_t<F>*>(p);
            };

            detail::scoped_jsvalue then(
                ctx, JS_NewCClosure(ctx, closure, nullptr, finalizer, 0, 0, cbptr));
            scoped_value<JSAtom, JS_FreeAtom> atom(ctx, JS_NewAtom(ctx, "then"));
            detail::scoped_jsvalue ret(ctx, JS_Invoke(ctx, v, atom.get(), 1, &then.get()));

            if (JS_IsException(ret.get()))
                throw exception(ctx);
        }
    };

    template<typename Key>
    detail::property_proxy<Key>::operator value() const { return as<value>(); }

    template<typename Key>
    value detail::property_proxy<Key>::eval_this(std::string_view buffer, const char* filename, int flags) const
    {
        return as<value>().eval_this(buffer, filename, flags);
    }
}
