#include "js_traits.h"
#include "promise.h"
#include "value.h"

namespace qjs
{
    value js_traits<value>::unwrap(JSContext* ctx, JSValueConst val)
    {
        return value(ctx, JS_DupValue(ctx, val));
    }

    JSValue js_traits<value>::wrap(JSContext* ctx, value val) noexcept
    {
        return val.release();
    }

    promise js_traits<promise>::unwrap(JSContext* ctx, JSValueConst val)
    {
        throw exception(ctx, JS_TYPE_ERROR, "Can't unwrap promise");
    }

    JSValue js_traits<promise>::wrap(JSContext* ctx, promise val) noexcept
    {
        return val.m_promise.release();
    }
}
