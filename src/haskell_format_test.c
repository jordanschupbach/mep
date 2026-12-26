// mep's Haskell formatter, driven directly.
//
// `mep-haskell-format-test` runs the checks below (each expected output is
// what ormolu 0.8 prints for the input);
// `mep-haskell-format-test --format FILE...` prints each file formatted ('-'
// reads stdin), for tools/format_compare.py; a refused file prints
// `FILE:LINE: why` on stderr and the run exits 1.
#include "haskell_format.h"

#include "base/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures;
static int g_checks;

static int format_files(int argc, char **argv) {
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        const char *arg = argv[i];
        Str source = STR_INIT;
        if (!strcmp(arg, "-")) {
            char buffer[4096];
            size_t count;
            while ((count = fread(buffer, 1, sizeof buffer, stdin)) != 0) str_append_n(&source, buffer, count);
        } else if (!fs_read_file(arg, &source)) {
            fprintf(stderr, "%s:0: cannot read\n", arg);
            status = 1;
            continue;
        }
        HaskellFormatResult result = haskell_format(str_view(&source));
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        haskell_format_free(&result);
        str_free(&source);
    }
    return status;
}

static void check_format(const char *name, const char *input, const char *expected) {
    ++g_checks;
    HaskellFormatResult r = haskell_format(sv_from_cstr(input));
    if (!r.ok) {
        fprintf(stderr, "FAIL %s: refused: %d: %s\n", name, r.error_line, str_cstr(&r.error));
        ++g_failures;
    } else if (strcmp(str_cstr(&r.text), expected) != 0) {
        fprintf(stderr, "FAIL %s:\n--- expected\n%s--- got\n%s---\n", name, expected, str_cstr(&r.text));
        ++g_failures;
    } else {
        // idempotence
        HaskellFormatResult again = haskell_format(str_view(&r.text));
        if (!again.ok || strcmp(str_cstr(&again.text), expected) != 0) {
            fprintf(stderr, "FAIL %s: not idempotent:\n%s", name, again.ok ? str_cstr(&again.text) : str_cstr(&again.error));
            ++g_failures;
        }
        haskell_format_free(&again);
    }
    haskell_format_free(&r);
}

static void check_refused(const char *name, const char *input) {
    ++g_checks;
    HaskellFormatResult r = haskell_format(sv_from_cstr(input));
    if (r.ok) {
        fprintf(stderr, "FAIL %s: formatted, expected a refusal:\n%s", name, str_cstr(&r.text));
        ++g_failures;
    }
    haskell_format_free(&r);
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "--format")) return format_files(argc, argv);

    check_format("module header", "module   M   where\nx   =   1\n", "module M where\n\nx = 1\n");
    check_format("blank line between declarations", "module M where\nf :: Int\nf = 1\ng = 2\n",
                 "module M where\n\nf :: Int\nf = 1\n\ng = 2\n");
    check_format("consecutive signatures stay together", "a :: Int\nb :: Int\na = 1\nb = 2\n",
                 "a :: Int\nb :: Int\na = 1\n\nb = 2\n");
    check_format("single constraint gets parentheses", "f :: Ord a => a -> a\nf = id\n",
                 "f :: (Ord a) => a -> a\nf = id\n");
    check_format("forall", "f :: forall a . Show a => a -> String\nf = show\n",
                 "f :: forall a. (Show a) => a -> String\nf = show\n");
    check_format("multi-line application",
                 "x = foo a\n  b\n  c\n",
                 "x =\n  foo\n    a\n    b\n    c\n");
    check_format("dollar chain", "x = foo $\n  bar $\n  baz\n    qux\n",
                 "x =\n  foo $\n    bar $\n      baz\n        qux\n");
    check_format("operators by precedence", "x = a\n  + b * c\n  - d\n",
                 "x =\n  a\n    + b * c\n    - d\n");
    check_format("export list",
                 "module M (Foo(..), Bar(A,B), baz\n  , qux) where\nx = 1\n",
                 "module M\n  ( Foo (..),\n    Bar (A, B),\n    baz,\n    qux,\n  )\nwhere\n\nx = 1\n");
    check_format("imports sorted and merged",
                 "import Data.Map (fromList, Map, (!))\nimport Prelude\n\nimport Control.Monad -- trailing\n"
                 "import Data.Map (toList)\nx = 1\n",
                 "import Control.Monad -- trailing\nimport Data.Map (Map, fromList, toList, (!))\nimport Prelude\n\nx = 1\n");
    check_format("language pragmas split and sorted",
                 "{-# LANGUAGE OverloadedStrings, LambdaCase #-}\n{-# LANGUAGE GHC2021 #-}\nmodule M where\n",
                 "{-# LANGUAGE GHC2021 #-}\n{-# LANGUAGE LambdaCase #-}\n{-# LANGUAGE OverloadedStrings #-}\n\nmodule M where\n");
    check_format("qualified after the module name with GHC2021",
                 "{-# LANGUAGE GHC2021 #-}\nmodule M where\nimport qualified Data.Text as T\n",
                 "{-# LANGUAGE GHC2021 #-}\n\nmodule M where\n\nimport Data.Text qualified as T\n");
    check_format("line comment gets a space", "x = 1 --x\n", "x = 1 -- x\n");
    check_format("where clause", "f x = y\n  where y = x\n", "f x = y\n  where\n    y = x\n");
    check_format("guards", "f x | x > 0 = 1\n    | otherwise = 0\n",
                 "f x\n  | x > 0 = 1\n  | otherwise = 0\n");
    check_format("do block", "main = do\n    putStrLn \"a\"\n    x <- getLine\n    print x\n",
                 "main = do\n  putStrLn \"a\"\n  x <- getLine\n  print x\n");
    check_format("case", "f x = case x of\n        Just y -> y\n        Nothing -> 0\n",
                 "f x = case x of\n  Just y -> y\n  Nothing -> 0\n");
    check_format("data with deriving", "data T = A | B Int deriving Show\n",
                 "data T = A | B Int deriving (Show)\n");
    check_format("record", "data R = R { a :: Int, b :: String }\n",
                 "data R = R {a :: Int, b :: String}\n");
    check_format("haddock", "-- |Doc\n--  more\nf :: Int\nf = 1\n", "-- | Doc\n--   more\nf :: Int\nf = 1\n");
    check_format("blank lines in do kept once",
                 "main = do\n  a\n\n\n  b\n", "main = do\n  a\n\n  b\n");

    check_refused("syntax error", "f = (\n");
    check_refused("CPP", "#if FOO\nx = 1\n#endif\n");

    if (g_failures) {
        fprintf(stderr, "haskell_format_test: %d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    printf("haskell_format_test: %d checks passed\n", g_checks);
    return 0;
}
