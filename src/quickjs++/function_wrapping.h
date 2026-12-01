#pragma once
#include "exception.h"
#include "function_traits.h"
#include "utility.h"
#include <optional>

namespace qjs
{
    namespace detail
    {
        template<typename... Args>
        class wrapped_args
        {
        public:
            explicit wrapped_args(JSContext* ctx, Args&&... args) : m_storage(ctx)
            {
                (m_storage.add(std::forward<Args>(args)), ...);
            }

            JSValue* data() { return m_storage.size > 0 ? m_storage.data.data() : nullptr; }
            std::size_t size() const { return m_storage.size; }
        private:
            struct storage
            {
                JSContext* ctx;
                std::array<JSValue, sizeof...(Args)> data{};
                std::size_t size{};

                explicit storage(JSContext* ctx) : ctx(ctx) {}

                ~storage()
                {
                    for (std::size_t i = 0; i < size; ++i)
                        JS_FreeValue(ctx, data[i]);
                }

                template<typename T>
                void add(T&& arg)
                {
                    using U = std::decay_t<T>;
                    if constexpr (!std::is_same_v<U, JSContext*>)
                        data[size++] = js_traits<U>::wrap(ctx, std::forward<T>(arg));
                }
            } m_storage;
        };

        template<typename T, std::size_t I, std::size_t NArgs>
        struct unwrap_arg_impl
        {
            static auto unwrap(JSContext* ctx, int argc, JSValueConst* argv)
            {
                if (argc <= I)
                    throw exception(ctx, JS_TYPE_ERROR, "Expected at least %zu arguments but received %d", NArgs, argc);
                return js_traits<T>::unwrap(ctx, argv[I]);
            }
        };

        template<typename T, std::size_t I, std::size_t NArgs>
        struct unwrap_arg_impl<std::optional<T>, I, NArgs>
        {
            static std::optional<T> unwrap(JSContext* ctx, int argc, JSValueConst* argv)
            {
                if (argc <= I)
                    return std::nullopt;
                return js_traits<T>::unwrap(ctx, argv[I]);
            }
        };

        template<typename T, std::size_t I, std::size_t NArgs>
        struct unwrap_arg_impl<rest<T>, I, NArgs>
        {
            static rest<T> unwrap(JSContext* ctx, int argc, JSValueConst* argv)
            {
                static_assert(I == NArgs - 1, "The `rest` argument must be the last function argument.");
                rest<T> result;
                result.reserve(argc - I);
                for (std::size_t i = I; i < argc; ++i)
                    result.push_back(js_traits<T>::unwrap(ctx, argv[i]));
                return result;
            }
        };

        template<typename Tuple, std::size_t Offset>
        auto unwrap_args_impl(JSContext* ctx, int argc, JSValueConst* argv)
        {
            return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
                return std::make_tuple(
                    unwrap_arg_impl<
                        std::decay_t<std::tuple_element_t<Is + Offset, Tuple>>,
                        Is,
                        sizeof...(Is)>
                    ::unwrap(ctx, argc, argv)...
                );
            }(std::make_index_sequence<std::tuple_size_v<Tuple> - Offset>());
        }

        template<typename Tuple, std::size_t Begin = 0>
        auto unwrap_args(JSContext* ctx, int argc, JSValueConst* argv)
        {
            static constexpr std::size_t TupleSize = std::tuple_size_v<Tuple>;
            if constexpr (Begin >= TupleSize)
            {
                return std::tuple<>();
            }
            else if constexpr (std::is_same_v<std::tuple_element_t<Begin, Tuple>, JSContext*>)
            {
                if constexpr (TupleSize == Begin + 1)
                    return std::make_tuple(ctx);
                else
                    return std::tuple_cat(std::make_tuple(ctx), unwrap_args_impl<Tuple, Begin + 1>(ctx, argc, argv));
            }
            else
            {
                return unwrap_args_impl<Tuple, Begin>(ctx, argc, argv);
            }
        }

        template<bool PassThis, typename Function>
        auto apply_unwrapped(Function&& f, JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
        {
            using Traits = function_traits<Function>;
            using Args = typename Traits::args;
            if constexpr (std::is_member_function_pointer_v<std::remove_reference_t<Function>>)
            {
                using Owner = typename Traits::owner_type;
                if constexpr (PassThis)
                {
                    return std::apply(std::forward<Function>(f), std::tuple_cat(
                        std::make_tuple(unwrap_arg_impl<Owner, 0, 1>::unwrap(ctx, 1, &this_val)),
                        unwrap_args<Args>(ctx, argc, argv)
                    ));
                }
                else
                {
                    return std::apply(std::forward<Function>(f), std::tuple_cat(
                        std::make_tuple(unwrap_arg_impl<Owner, 0, 1>::unwrap(ctx, 1, &argv[0])),
                        unwrap_args<Args>(ctx, argc - 1, argv + 1)
                    ));
                }
            }
            else if constexpr (PassThis)
            {
                using FirstArg = std::decay_t<std::tuple_element_t<0, Args>>;
                return std::apply(std::forward<Function>(f), std::tuple_cat(
                    std::make_tuple(unwrap_arg_impl<FirstArg, 0, 1>::unwrap(ctx, 1, &this_val)),
                    unwrap_args<Args, 1>(ctx, argc, argv)
                ));
            }
            else
            {
                return std::apply(std::forward<Function>(f), unwrap_args<Args>(ctx, argc, argv));
            }
        }

        template<bool PassThis, typename Function>
        JSValue wrap_call(JSContext* ctx, Function&& f, JSValueConst this_val, int argc, JSValueConst* argv)
        {
            using R = typename function_traits<Function>::result_type;
            try
            {
                if constexpr (std::is_void_v<R>)
                {
                    apply_unwrapped<PassThis>(std::forward<Function>(f), ctx, this_val, argc, argv);
                    return JS_NULL;
                }
                else
                {
                    return js_traits<std::decay_t<R>>::wrap(ctx,
                        apply_unwrapped<PassThis>(std::forward<Function>(f), ctx, this_val, argc, argv));
                }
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

        template<typename Functor, bool PassThis>
        JSValue make_functor_closure(Functor&& functor, JSContext* ctx, const char* name)
        {
            auto fptr = new std::decay_t<Functor>(std::forward<Functor>(functor));

            JSCClosure* closure = [](JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int, void* opaque) {
                if (auto func = static_cast<std::decay_t<Functor>*>(opaque))
                    return detail::wrap_call<PassThis>(ctx, *func, this_val, argc, argv);
                return JS_NULL;
            };

            JSCClosureFinalizerFunc* finalizer = [](void* p) {
                delete static_cast<std::decay_t<Functor>*>(p);
            };

            return JS_NewCClosure(ctx, closure, name, finalizer, function_traits<Functor>::arity, 0, fptr);
        }
    }
}
