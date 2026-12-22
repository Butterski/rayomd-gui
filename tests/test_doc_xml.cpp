// SPDX-License-Identifier: Apache-2.0
#include "doc/xml.h"
#include "runner.h"

#include <string>

using rgui::doc::XmlReader;

namespace {

// Every token: "<name a=v", ">name", "'text", "[cdata", "." for the end, "!" for an error.
std::string Tokens(std::string_view xml) {
    XmlReader reader(xml);
    std::string out;
    for (int i = 0; i < 100000; i++) {
        const XmlReader::Token token = reader.Next();
        if (token == XmlReader::Token::Start) {
            out += "<" + std::string(reader.Name());
            for (const auto& pair : reader.Attributes()) out += " " + std::string(pair.name) + "=" + std::string(pair.value);
        } else if (token == XmlReader::Token::End) {
            out += ">" + std::string(reader.Name());
        } else if (token == XmlReader::Token::Text) {
            out += (reader.Cdata() ? "[" : "'") + std::string(reader.Text());
        } else {
            return out + (token == XmlReader::Token::Done ? "." : "!");
        }
    }
    return out + "?";
}

} // namespace

RGUI_TEST("doc.xml.tokens") {
    CHECK_EQ(Tokens("<?xml version=\"1.0\"?><a b=\"1\" c='x>\"y'>t<b/>u</a>"), "<a b=1 c=x>\"y't<b>b'u>a.");
    CHECK_EQ(Tokens("<!DOCTYPE html PUBLIC \"-//W3C//DTD>\" 'x'><w:p  w:x = \"a&amp;b\"\n/>"), "<w:p w:x=a&amp;b>w:p.");
    CHECK_EQ(Tokens("<a><!-- <b> --><![CDATA[<c>&amp;]]>&lt;</a >\n"), "<a[<c>&amp;'&lt;>a'\n.");
    // Not well formed: never more than the tokens before it.
    for (const char* bad : {"<a>", "<a></b>", "<a b></a>", "<a b=1></a>", "<a b=\"1></a>", "<a", "</a>", "<", "< a/>", "<a/", "<a><!--x</a>",
                            "<a><![CDATA[x</a>", "<!DOCTYPE a [<!ENTITY b \"c\">]><a/>", "<a><!ELEMENT></a>", "<a><?x</a>"}) {
        const std::string tokens = Tokens(bad);
        CHECK_EQ(tokens.back(), '!');
    }
    CHECK_EQ(Tokens(""), ".");
    std::string deep;
    for (size_t i = 0; i <= XmlReader::kMaxDepth; i++) deep += "<a>";
    CHECK(Tokens(deep).back() == '!');
}

RGUI_TEST("doc.xml.skip") {
    XmlReader reader("<a><b x='1'><c/>t</b><d/></a>");
    CHECK(reader.Next() == XmlReader::Token::Start);
    CHECK(reader.Next() == XmlReader::Token::Start);
    CHECK_EQ(reader.Attribute("x"), "1");
    CHECK(!reader.HasAttribute("y"));
    CHECK_EQ(reader.Depth(), 2u);
    CHECK(reader.Skip());
    CHECK_EQ(reader.Depth(), 1u);
    CHECK(reader.Next() == XmlReader::Token::Start);
    CHECK_EQ(reader.LocalName(), "d");
    CHECK(reader.Skip());
    CHECK(reader.Next() == XmlReader::Token::End);
    CHECK_EQ(reader.Name(), "a");
    CHECK(reader.Next() == XmlReader::Token::Done);
}

RGUI_TEST("doc.xml.text") {
    using rgui::doc::Decoded;
    CHECK_EQ(Decoded("a &amp; b &lt;&gt;&quot;&apos;&nbsp;"), "a & b <>\"'\xC2\xA0");
    CHECK_EQ(Decoded("&#65;&#x42;&#X43;&#x1F600;"), "ABC\xF0\x9F\x98\x80");
    CHECK_EQ(Decoded("&unknown; & &#; &#x; &#0; &#xD800; &#x110000; &#12a;"), "&unknown; & &#; &#x; &#0; &#xD800; &#x110000; &#12a;");
    CHECK_EQ(Decoded("0123456789abcdef0123456789abcde&amp;\xC5\xBC\xFF!"), "0123456789abcdef0123456789abcde&\xC5\xBC\xEF\xBF\xBD!");
    CHECK_EQ(rgui::doc::ToInt(" -42x"), -42);
    CHECK_EQ(rgui::doc::ToInt("x", 7), 7);
    CHECK_EQ(rgui::doc::ToInt("99999999999", 7), 7);
    size_t length = 0;
    CHECK_NEAR(rgui::doc::ToDouble("1.5em", &length), 1.5, 1e-12);
    CHECK_EQ(length, 3u);
    CHECK_NEAR(rgui::doc::ToDouble("-.25e2px", &length), -25, 1e-9);
    CHECK_EQ(length, 6u);
    CHECK_NEAR(rgui::doc::ToDouble("3.", &length), 3, 1e-12);
    CHECK_EQ(length, 2u);
    rgui::doc::ToDouble("em", &length);
    CHECK_EQ(length, 0u);
}
