#pragma once
#include "quickjs_fwd.h"
#include <string>

/** Basic reimplementation of the private JSErrorEnum with publicly exposed error types. */
enum JSErrorEnum
{
    JS_INTERNAL_ERROR,
    JS_PLAIN_ERROR,
    JS_RANGE_ERROR,
    JS_REFERENCE_ERROR,
    JS_SYNTAX_ERROR,
    JS_TYPE_ERROR
};

namespace qjs
{
    /** Exception type.
     *  Indicates that exception has occured in JS context.
     */
    class exception
    {
    public:
        explicit exception(JSContext* ctx) noexcept : m_ctx(ctx) {}
        exception(JSContext* ctx, JSErrorEnum error, const char* fmt, ...);

        /** Get the associated context. */
        context& get_context() const;

        /** Generate a message for this exception. */
        std::string get_message() const;

        /** Clears and returns the occurred exception. */
        value get_value() const;
    private:
        JSContext* m_ctx;
    };

    std::string error_message(const qjs::value& error);
}
