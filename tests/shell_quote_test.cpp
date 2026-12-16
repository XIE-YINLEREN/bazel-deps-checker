#include <gtest/gtest.h>

#include <string>

#include "common/ShellQuote.h"

TEST(ShellQuoteTest, QuotesSpacesAndSingleQuotes) {
    EXPECT_EQ(ShellQuote("simple"), "'simple'");
    EXPECT_EQ(ShellQuote("a b"), "'a b'");
    EXPECT_EQ(ShellQuote("it's"), "'it'\\''s'");
    EXPECT_EQ(ShellQuote("; rm -rf /"), "'; rm -rf /'");
}
