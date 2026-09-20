// SPDX-License-Identifier: BSD-3-Clause-Clear
#pragma once

#include <stdarg.h>
#ifdef _WIN32
#include <windows.h>
#endif

static int terminal_stdout_color;
static int terminal_stderr_color;

static int terminal_supports_color(FILE *stream)
{
   const char *no_color = getenv("NO_COLOR");
   const char *term = getenv("TERM");
   if ((no_color && *no_color) || (term && !strcmp(term, "dumb")))
      return 0;
#ifdef _WIN32
   HANDLE handle = GetStdHandle(stream == stdout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
   DWORD mode;
   return GetConsoleMode(handle, &mode) &&
          SetConsoleMode(handle, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
   return isatty(fileno(stream));
#endif
}

static const char *terminal_color(const char *color)
{
   return terminal_stdout_color ? color : "";
}

static int terminal_print(FILE *stream, const char *color, const char *format, va_list args)
{
   int enabled = stream == stdout ? terminal_stdout_color : terminal_stderr_color;
   int result;
   if (enabled) fputs(color, stream);
   result = vfprintf(stream, format, args);
   if (enabled) fputs("\033[0m", stream);
   return result;
}

static int terminal_printf(const char *color, const char *format, ...)
{
   va_list args;
   int result;
   va_start(args, format);
   result = terminal_print(stdout, color, format, args);
   va_end(args);
   return result;
}

static int terminal_diagnostic(FILE *stream, const char *format, ...)
{
   va_list args;
   int result;
   va_start(args, format);
   result = terminal_print(stream, !strncmp(format, "warning:", 8) ? "\033[33m" : "\033[31m", format, args);
   va_end(args);
   return result;
}
