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
     *  Indicates that an exception has occured in a JS context.
     *  Access to the exception value is not thread-safe.
     */
    class exception : public std::exception
    {
    public:
        explicit exception(JSContext* ctx) noexcept : m_ctx(ctx) {}
        exception(JSContext* ctx, JSErrorEnum error, const char* fmt, ...) noexcept;

        /** Get the associated context. */
        context& get_context() const;

        /** Generate a message for this exception. Does not clear the exception value. */
        const std::string& get_message() const;

        /** Clears and returns the occurred exception. */
        value get_value() const;

        const char* what() const noexcept override;
    private:
        JSContext* m_ctx;
        mutable std::string m_message;
        mutable bool m_hasMessage{};
    };

    std::string error_message(const qjs::value& error);
    JSValue make_error(JSContext* ctx, JSErrorEnum error, const char* fmt, ...) noexcept;
    JSValue make_error(JSContext* ctx, JSErrorEnum error, const char* fmt, va_list ap) noexcept;
}
