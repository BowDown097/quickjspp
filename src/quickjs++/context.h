#pragma once
#include "value.h"
#include <filesystem>

#ifdef __cpp_impl_reflection
#include <meta>
#endif

namespace qjs
{
    namespace detail
    {
        std::optional<std::string> read_file(const std::filesystem::path& filepath);
        std::string to_uri(std::string_view filename);
    }

    /** Wrapper over JSContext * ctx
     *  Calls JS_SetContextOpaque(ctx, this); on construction and JS_FreeContext on destruction
     */
    class context
    {
        friend class module;
    public:
        /** Data type returned by the module loader function. */
        struct module_data
        {
            std::optional<std::string> source, url;
            module_data() = default;
            explicit module_data(std::optional<std::string> source)
                : source(std::move(source)) {}
            module_data(std::optional<std::string> url, std::optional<std::string> source)
                : source(std::move(source)), url(std::move(url)) {}
        };

        JSContext* ctx;

        /** Function called to obtain the source of a module. */
        std::function<module_data(std::string_view)> module_loader = [](std::string_view filename) {
            return module_data(detail::to_uri(filename), detail::read_file(filename));
        };

        /** Callback triggered when a Promise rejection won't ever be handled. */
        std::function<void(value)> on_unhandled_promise_rejection;

        explicit context(runtime& rt);
        explicit context(JSRuntime* rt);
        explicit context(JSContext* ctx);

        context(const context&) = delete;
        context& operator=(const context&) = delete;

        context(context&&) noexcept;
        context& operator=(context&& other) noexcept;

        ~context();

        template<typename Function>
        void enqueue_job(Function&& job)
        {
            JSValue job_val = js_traits<std::function<void()>>::wrap(ctx, std::forward<Function>(job));
            int err = JS_EnqueueJob(ctx, [](JSContext* ctx, int argc, JSValueConst* argv){
                try
                {
                    assert(argc >= 1);
                    js_traits<std::function<void()>>::unwrap(ctx, argv[0])();
                }
                catch (const exception&)
                {
                    return JS_EXCEPTION;
                }
                catch (const std::exception& err)
                {
                    JS_ThrowInternalError(ctx, "%s", err.what());
                    return JS_EXCEPTION;
                }
                catch (...)
                {
                    JS_ThrowInternalError(ctx, "Unknown error");
                    return JS_EXCEPTION;
                }
                return JS_UNDEFINED;
            }, 1, &job_val);
            JS_FreeValue(ctx, job_val);
            if(err < 0)
                throw exception(ctx);
        }

        /** Create module and return a reference to it. */
        module& add_module(const char* name);

        /** Returns `globalThis`. */
        value global()
        {
            return value(ctx, JS_GetGlobalObject(ctx));
        }

        /** Returns new Object(). */
        value new_object()
        {
            return value(ctx, JS_NewObject(ctx));
        }

        /** Returns JS value converted from C++ object `val`. */
        template <typename T>
        value new_value(T&& val)
        {
            return value(ctx, std::forward<T>(val));
        }

        /** Returns current exception associated with context and clears it.
         *  Should be called when qjs::exception is caught.
         */
        value get_exception()
        {
            return value(ctx, JS_GetException(ctx));
        }

        /** Register class T for conversions to/from std::shared_ptr<T> to work.
         *  Wherever possible, module.register_class<T>("T")... should be used instead.
         *  @tparam T Class type
         *  @param name Class name in JS engine
         *  @param proto JS class prototype or JS_UNDEFINED. Can be created with class_registrar.
        */
        template <typename T> requires std::is_class_v<T>
        void register_class(const char* name = qjs_short_nameof<T>(), JSValue proto = JS_NULL)
        {
            js_traits<std::shared_ptr<T>>::register_class(ctx, name, proto);
        }

        /// @see JS_Eval
        value eval(std::string_view buffer, const char* filename = "<eval>", int flags = 0);

        value eval_file(const char* filename, int flags = 0);

        /// @see JS_ParseJSON
        value from_json(std::string_view buffer, const char* filename = "<fromJSON>");

        /** Get qjs::context from JSContext opaque pointer */
        static context& get(JSContext* ctx);
    private:
        std::vector<module> m_modules;

        void init();
        void reset();
    };

    /** Module wrapper
     *  Workaround for lack of opaque pointer for module load function.
     */
    class module
    {
        using nvp = std::pair<const char*, value>;
    public:
        module(JSContext* ctx, const char* name);
        module(const module&) = delete;
        module(module&&) = default;

        module& add(const char* name, JSValue&& value);

        template<has_js_traits T>
        module& add(const char* name, T&& value)
        {
            return add(name, js_traits<T>::wrap(m_ctx, std::forward<T>(value)));
        }

    #ifdef __cpp_impl_reflection
        template<typename T> requires std::is_class_v<T>
        class_registrar<T> reflect_class(const char* name = qjs_short_nameof<T>())
        {
            constexpr auto acctx = std::meta::access_context::current();
            constexpr auto members = std::define_static_array(std::meta::members_of(^^T, acctx));

            class_registrar<T> reg(name, context::get(m_ctx), this);

            template for (constexpr std::meta::info B : std::define_static_array(std::meta::bases_of(^^T, acctx)))
            {
                using base_t = [:std::meta::type_of(B):];
                if (!js_traits<std::shared_ptr<base_t>>::is_registered())
                    reflect_class<base_t>();
                reg.template base<base_t>();
            }

            // because .constructor needs to be called before .static_member,
            // we need to run through the constructor(s) first.
            // we can also only add one constructor, so we're taking the first one.
            constexpr auto ctor = std::ranges::find_if(members, is_normal_constructor);
            if constexpr (ctor != members.end())
            {
                using params_t = [:param_types(*ctor):];
                add_constructor_with(reg, static_cast<params_t*>(nullptr));
            }

            template for (constexpr std::meta::info M : members)
            {
                constexpr const char* member_name = std::define_static_string(std::meta::display_string_of(M));
                if constexpr (std::meta::is_static_member(M))
                    reg.template static_member<&[:M:]>(member_name);
                else if constexpr (is_normal_member(M))
                    reg.template member<&[:M:]>(member_name);
            }

            return reg;
        }
    #endif

        template<typename T> requires std::is_class_v<T>
        class_registrar<T> register_class(const char* name = qjs_short_nameof<T>())
        {
            return class_registrar<T>(name, context::get(m_ctx), this);
        }

        template<typename E> requires std::is_enum_v<E>
        enum_registrar<E> register_enum(const char* name = qjs_short_nameof<E>())
        {
            return enum_registrar<E>(name, context::get(m_ctx), this);
        }
    private:
        JSContext* m_ctx;
        JSModuleDef* m_def;
        std::vector<nvp> m_exports;
        const char* m_name;

        static bool set_export(JSContext* ctx, JSModuleDef* m, const nvp& e);

    #ifdef __cpp_impl_reflection
        template<typename... Ts>
        struct type_list {};

        template<typename T, typename... Ts>
        static class_registrar<T>& add_constructor_with(class_registrar<T>& reg, type_list<Ts...>*)
        {
            return reg.template constructor<Ts...>();
        }

        static consteval bool is_normal_constructor(std::meta::info I)
        {
            return std::meta::is_constructor(I) &&
                   !std::meta::is_copy_constructor(I) &&
                   !std::meta::is_move_constructor(I);
        }

        static consteval bool is_normal_member(std::meta::info I)
        {
            return std::meta::is_nonstatic_data_member(I) ||
                   (std::meta::is_function(I) &&
                    !std::meta::is_constructor(I) &&
                    !std::meta::is_special_member_function(I));
        }

        static consteval std::meta::info param_types(std::meta::info I)
        {
            return std::meta::substitute(^^type_list,
                std::meta::parameters_of(I) | std::views::transform(std::meta::type_of));
        }
    #endif
    };

    /** Helper class to register enum types. */
    template<typename E, typename Class /* = std::nullptr_t */> requires std::is_enum_v<E>
    class enum_registrar
    {
        template<typename T> requires std::is_class_v<T>
        friend class class_registrar;
    public:
        enum_registrar(const char* name, context& context, module* module = nullptr)
            : m_context(context), m_name(name), m_object(context.new_object()), m_parent(module) {}

        enum_registrar(const char* name, context& context, value parent)
            : m_context(context), m_name(name), m_object(context.new_object()), m_parent(std::move(parent)) {}

        explicit enum_registrar(context& context, module* module = nullptr)
            : enum_registrar(qjs_short_nameof<E>(), context, module) {}

        enum_registrar(context& context, value parent)
            : enum_registrar(qjs_short_nameof<E>(), context, std::move(parent)) {}

        ~enum_registrar()
        {
            JS_PreventExtensions(m_context.ctx, m_object.v);
            if (module** m = std::get_if<module*>(&m_parent); m && *m)
                (*m)->add(m_name, std::move(m_object));
            else if (class value* v = std::get_if<class value>(&m_parent))
                (*v)[m_name] = std::move(m_object);
            else
                m_context.global()[m_name] = std::move(m_object);
        }

        /** Allows returning back to class_registrar when using enum_(). */
        Class& end() requires (!std::same_as<Class, std::nullptr_t>)
        {
            return *m_class;
        }

        template<E V>
        enum_registrar& value(const char* name = qjs_nameof_enum<V>())
        {
            using U = std::underlying_type_t<E>;
            JS_DefinePropertyValueStr(
                m_context.ctx,
                m_object.v,
                name,
                js_traits<U>::wrap(m_context.ctx, static_cast<U>(V)),
                JS_PROP_ENUMERABLE);
            return *this;
        }
    private:
        Class* m_class{};
        context& m_context;
        const char* m_name;
        class value m_object;
        std::variant<module*, class value> m_parent;
    };

    /** Helper class to register class members and constructors.
     *  See fun, constructor.
     *  Actual registration occurs at object destruction.
     */
    template<typename T> requires std::is_class_v<T>
    class class_registrar
    {
    public:
        class_registrar(const char* name, context& context, module* module = nullptr)
            : m_ctor(JS_NULL),
              m_context(context),
              m_name(name),
              m_parent(module),
              m_prototype(context.new_object()) {}

        explicit class_registrar(context& context, module* module = nullptr)
            : class_registrar(qjs_short_nameof<T>(), context, module) {}

        class_registrar(const char* name, context& context, value parent)
            : m_ctor(JS_NULL),
              m_context(context),
              m_name(name),
              m_parent(std::move(parent)),
              m_prototype(context.new_object()) {}

        explicit class_registrar(context& context, value parent)
            : class_registrar(qjs_short_nameof<T>(), context, std::move(parent)) {}

        class_registrar(const class_registrar&) = delete;
        class_registrar(class_registrar&&) = default;

        ~class_registrar()
        {
            m_context.register_class<T>(m_name, std::move(m_prototype));
        }

        /** Sets the base class.
         *  @tparam B The base class in question
         */
        template<typename B> requires (std::is_class_v<B> && !std::same_as<B, T>)
        class_registrar& base()
        {
            assert(js_traits<std::shared_ptr<B>>::is_registered() && "base class is not registered");
            js_traits<std::shared_ptr<T>>::template ensure_can_cast_to_base<B>(m_context.ctx);

            JSValue base_proto = JS_GetClassProto(m_context.ctx, js_traits<std::shared_ptr<B>>::qjs_class_id);
            int err = JS_SetPrototype(m_context.ctx, m_prototype.v, base_proto);
            JS_FreeValue(m_context.ctx, base_proto);

            if (err < 0)
                throw exception(m_context.ctx);

            return *this;
        }

        /** Add class constructor.
         *  @tparam Args Constructor arguments
         *  @param name Constructor name (if not specified, class name will be used)
         */
        template<typename... Args> requires std::constructible_from<T, Args...>
        class_registrar& constructor(const char* name = nullptr)
        {
            if (!name || name[0] == '\0')
                name = m_name;

            m_ctor = m_context.new_value(ctor_wrapper<T, Args...> { name });
            JS_SetConstructor(m_context.ctx, m_ctor.v, m_prototype.v);

            if (module** m = std::get_if<module*>(&m_parent); m && *m)
                (*m)->add(name, value(m_ctor));
            else if (value* v = std::get_if<value>(&m_parent))
                (*v)[name] = value(m_ctor);
            else
                m_context.global()[name] = value(m_ctor);

            return *this;
        }

        template<typename E> requires std::is_enum_v<E>
        enum_registrar<E, class_registrar<T>> enum_(const char* name = qjs_short_nameof<E>())
        {
            assert(!JS_IsNull(m_ctor.v) && "You should call .constructor before .static_member");

            enum_registrar<E, class_registrar<T>> reg(name, m_context, m_ctor);
            reg.m_class = this;
            return reg;
        }

        /** Add free function. */
        template<bool OperateAsMember = false, typename F>
            requires (std::is_function_v<std::remove_pointer_t<F>> ||
                      requires { &std::remove_reference_t<F>::operator(); })
        class_registrar& function(F&& f, const char* name)
        {
            if constexpr (OperateAsMember)
            {
                return function(fwrapper<F, true> { std::forward<F>(f), name });
            }
            else
            {
                m_prototype[name] = std::forward<F>(f);
                return *this;
            }
        }

        /** Add wrapped function. */
        template<detail::any_invocable Function, bool PassThis>
        class_registrar& function(fwrapper<Function, PassThis> f)
        {
            m_prototype[f.name] = std::move(f);
            return *this;
        }

        /** All qjs::Value members of T should be marked by mark<> for QuickJS garbage collector
         *  so that the cycle removal algorithm can find the other objects referenced by this object.
         */
        template <auto V> requires std::convertible_to<decltype(V), value T::*>
        class_registrar& mark()
        {
            std::vector<value T::*>& offsets = js_traits<std::shared_ptr<T>>::mark_offsets;
            if (std::ranges::find(offsets, V) == offsets.end())
                offsets.push_back(V);
            return *this;
        }

        /** Add class member function or class member variable.
         *  Example:
         *  struct T { int var; int func(); }
         *  qjs::module& module = context.add_module("module");
         *  module.register_class<T>("T").member<&T::var>("var").member<&T::func>("func");
         */
        template<auto M> requires std::is_member_pointer_v<decltype(M)>
        class_registrar& member(const char* name = qjs_nameof_member<M>())
        {
            js_traits<std::shared_ptr<T>>::template ensure_can_cast_to_base<M>(m_context.ctx);
            m_prototype.add_member<M>(name);
            return *this;
        }

        /** Add a property with custom getter and setter.
         *  Example:
         *  module.register_class<T>("T").property<&T::getX, &T::setX>("x");
         */
        template<auto FGet, auto FSet = nullptr>
        class_registrar& property(const char* name)
        {
            js_traits<std::shared_ptr<T>>::template ensure_can_cast_to_base<FGet>(m_context.ctx);
            js_traits<std::shared_ptr<T>>::template ensure_can_cast_to_base<FSet>(m_context.ctx);
            if constexpr (std::is_null_pointer_v<decltype(FSet)>)
                m_prototype.add_getter<FGet>(name);
            else
                m_prototype.add_getter_setter<FGet, FSet>(name);
            return *this;
        }

        /** Add a static member or function to the last added constructor.
         *  Example:
         *  struct T { static int var; static int func(); }
         *  module.register_class<T>("T").constructor<>("T").static_member<&T::var>("var").static_member<&T::func>("func");
         */
        template<auto M>
        class_registrar& static_member(const char* name = qjs_nameof_pointer<M>())
        {
            // this is here because building fails on MSVC when this is a template constraint,
            // even though this exact constraint is on qjs_nameof_pointer lol. MSVC is trash!
            static_assert(std::is_pointer_v<decltype(M)>);

            assert(!JS_IsNull(m_ctor.v) && "You should call .constructor before .static_member");
            js_traits<std::shared_ptr<T>>::template ensure_can_cast_to_base<M>(m_context.ctx);
            m_ctor.add_member<M>(name);
            return *this;
        }
    private:
        value m_ctor;
        context& m_context;
        const char* m_name;
        std::variant<module*, value> m_parent;
        value m_prototype;
    };
}
