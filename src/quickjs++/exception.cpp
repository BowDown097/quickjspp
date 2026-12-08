#include "exception.h"
#include "context.h"
#include <cstdarg>

namespace qjs
{
    exception::exception(JSContext* ctx, JSErrorEnum error, const char* fmt, ...) noexcept
        : m_ctx(ctx)
    {
        va_list args;
        va_start(args, fmt);
        JS_Throw(ctx, make_error(ctx, error, fmt, args));
        va_end(args);
    }

    context& exception::get_context() const
    {
        return context::get(m_ctx);
    }

    const std::string& exception::get_message() const
    {
        if (!m_hasMessage)
        {
            // QJS doesn't expose just the value, so we have to take it and then re-throw it
            qjs::value exc = get_value();
            m_message = error_message(exc);
            JS_Throw(m_ctx, exc.release());
            m_hasMessage = true;
        }

        return m_message;
    }

    value exception::get_value() const
    {
        return get_context().get_exception();
    }

    const char* exception::what() const noexcept
    {
        try
        {
            return get_message().c_str();
        }
        catch (...)
        {
            return "QuickJS exception";
        }
    }

    std::string error_message(const qjs::value& error)
    {
        if (!error.is_error())
            return !error.is_nullish() ? error.as<std::string>() : std::string{};

        auto name = error["name"].as<std::string_view>();
        auto message = error["message"].as<std::string_view>();
        auto stack = error["stack"].as<std::string_view>();

        std::string result;
        result.reserve(name.size() + 2 + message.size() + (stack.empty() ? 0 : 1 + stack.size()));
        result += name;
        result += ':';
        result += ' ';
        result += message;

        if (!stack.empty())
        {
            result += '\n';
            result += stack;
        }

        return result;
    }

    JSValue make_error(JSContext* ctx, JSErrorEnum error, const char* fmt, ...) noexcept
    {
        va_list args;
        va_start(args, fmt);
        JSValue result = make_error(ctx, error, fmt, args);
        va_end(args);
        return result;
    }

    JSValue make_error(JSContext* ctx, JSErrorEnum error, const char* fmt, va_list ap) noexcept
    {
        switch (error)
        {
        case JS_INTERNAL_ERROR: return JS_NewInternalErrorV(ctx, fmt, ap); break;
        case JS_PLAIN_ERROR: return JS_NewPlainErrorV(ctx, fmt, ap); break;
        case JS_RANGE_ERROR: return JS_NewRangeErrorV(ctx, fmt, ap); break;
        case JS_REFERENCE_ERROR: return JS_NewReferenceErrorV(ctx, fmt, ap); break;
        case JS_SYNTAX_ERROR: return JS_NewSyntaxErrorV(ctx, fmt, ap); break;
        case JS_TYPE_ERROR: return JS_NewTypeErrorV(ctx, fmt, ap); break;
        default: return JS_UNINITIALIZED;
        }
    }
}
