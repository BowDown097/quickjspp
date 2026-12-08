#pragma once
#include <quickjs++/value.h>

namespace qjs
{
    class promise
    {
        friend class js_traits<promise>;
    public:
        explicit promise(JSContext* ctx)
            : promise(ctx, create_container(ctx)) {}

        template<typename T> requires has_js_traits<std::remove_cvref_t<T>>
        void resolve(T&& val) const
        {
            value wrapped(m_ctx, std::forward<T>(val));
            JS_Call(m_ctx, m_resolve.v, JS_UNDEFINED, 1, &wrapped.v);
        }

        template<typename T> requires has_js_traits<std::remove_cvref_t<T>>
        void reject(T&& val) const
        {
            value wrapped(m_ctx, std::forward<T>(val));
            JS_Call(m_ctx, m_reject.v, JS_UNDEFINED, 1, &wrapped.v);
        }

        template<typename... Args>
        void reject(JSErrorEnum error, const char* fmt, Args&&... args) const
        {
            value errorv(m_ctx, make_error(m_ctx, error, fmt, std::forward<Args>(args)...));
            JS_Call(m_ctx, m_reject.v, JS_UNDEFINED, 1, &errorv.v);
        }
    private:
        JSContext* m_ctx;
        value m_promise;
        value m_resolve;
        value m_reject;

        struct container
        {
            JSValue promise;
            JSValue resolve;
            JSValue reject;
        };

        static container create_container(JSContext* ctx)
        {
            JSValue resolving_funcs[2];
            JSValue p = JS_NewPromiseCapability(ctx, resolving_funcs);
            return { p, resolving_funcs[0], resolving_funcs[1] };
        }

        promise(JSContext* ctx, container c)
            : m_ctx(ctx),
              m_promise(ctx, std::move(c.promise)),
              m_resolve(ctx, std::move(c.resolve)),
              m_reject(ctx, std::move(c.reject)) {}
    };
}
