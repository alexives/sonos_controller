#include "xml.h"

#include <cstdlib>

namespace sonos_core {

namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool is_name_end(char c) { return is_space(c) || c == '>' || c == '/' || c == '='; }

std::string_view local_name(std::string_view qname) {
  size_t colon = qname.find(':');
  return colon == std::string_view::npos ? qname : qname.substr(colon + 1);
}

void append_utf8(std::string &out, unsigned long cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

// Parsed start tag at doc[lt] == '<'.
struct Tag {
  std::string_view qname;
  size_t attrs_begin = 0, attrs_end = 0;  // range inside doc
  size_t end = 0;                         // index after '>'
  bool self_closing = false;
};

bool parse_start_tag(std::string_view doc, size_t lt, Tag &tag) {
  size_t i = lt + 1;
  size_t n0 = i;
  while (i < doc.size() && !is_name_end(doc[i]))
    i++;
  if (i == n0)
    return false;
  tag.qname = doc.substr(n0, i - n0);
  tag.attrs_begin = i;
  char quote = 0;
  while (i < doc.size()) {
    char c = doc[i];
    if (quote != 0) {
      if (c == quote)
        quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '>') {
      break;
    }
    i++;
  }
  if (i >= doc.size())
    return false;
  tag.self_closing = i > tag.attrs_begin && doc[i - 1] == '/';
  tag.attrs_end = tag.self_closing ? i - 1 : i;
  tag.end = i + 1;
  return true;
}

void parse_attrs(std::string_view s, std::map<std::string, std::string> &attrs) {
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && is_space(s[i]))
      i++;
    size_t n0 = i;
    while (i < s.size() && !is_name_end(s[i]))
      i++;
    if (i == n0) {
      i++;
      continue;
    }
    std::string_view name = s.substr(n0, i - n0);
    while (i < s.size() && is_space(s[i]))
      i++;
    if (i >= s.size() || s[i] != '=')
      continue;
    i++;
    while (i < s.size() && is_space(s[i]))
      i++;
    if (i >= s.size())
      break;
    char quote = s[i];
    if (quote != '"' && quote != '\'')
      continue;
    size_t v0 = ++i;
    while (i < s.size() && s[i] != quote)
      i++;
    attrs[std::string(local_name(name))] = xml_unescape(s.substr(v0, i - v0));
    i++;
  }
}

// Skips comments, processing instructions, CDATA and doctype at doc[lt].
// Returns the index after it, or 0 if doc[lt] starts an element tag.
size_t skip_special(std::string_view doc, size_t lt) {
  if (doc.compare(lt, 4, "<!--") == 0) {
    size_t e = doc.find("-->", lt + 4);
    return e == std::string_view::npos ? doc.size() : e + 3;
  }
  if (doc.compare(lt, 9, "<![CDATA[") == 0) {
    size_t e = doc.find("]]>", lt + 9);
    return e == std::string_view::npos ? doc.size() : e + 3;
  }
  if (lt + 1 < doc.size() && (doc[lt + 1] == '?' || doc[lt + 1] == '!')) {
    size_t e = doc.find('>', lt);
    return e == std::string_view::npos ? doc.size() : e + 1;
  }
  return 0;
}

// Index of the matching end tag for an element whose content starts at
// `from`, or npos. Counts nested elements of any name.
size_t find_close(std::string_view doc, size_t from, std::string_view qname, size_t &close_end) {
  int depth = 0;
  size_t i = from;
  while (true) {
    size_t lt = doc.find('<', i);
    if (lt == std::string_view::npos)
      return std::string_view::npos;
    if (size_t s = skip_special(doc, lt)) {
      i = s;
      continue;
    }
    if (lt + 1 < doc.size() && doc[lt + 1] == '/') {
      size_t gt = doc.find('>', lt);
      if (gt == std::string_view::npos)
        return std::string_view::npos;
      if (depth == 0) {
        std::string_view name = doc.substr(lt + 2, gt - lt - 2);
        while (!name.empty() && is_space(name.back()))
          name.remove_suffix(1);
        (void) qname;  // tolerate mismatched names in odd replies
        close_end = gt + 1;
        return lt;
      }
      depth--;
      i = gt + 1;
      continue;
    }
    Tag t;
    if (!parse_start_tag(doc, lt, t))
      return std::string_view::npos;
    if (!t.self_closing)
      depth++;
    i = t.end;
  }
}

}  // namespace

std::string XmlElement::text() const { return xml_unescape(this->inner); }

std::string xml_unescape(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++) {
    char c = s[i];
    if (c != '&') {
      out += c;
      continue;
    }
    // The ; of an entity is at most 10 places after the &.
    size_t semi = s.substr(0, i + 11).find(';', i);
    if (semi == std::string_view::npos) {
      out += c;
      continue;
    }
    std::string_view ent = s.substr(i + 1, semi - i - 1);
    if (ent == "lt")
      out += '<';
    else if (ent == "gt")
      out += '>';
    else if (ent == "amp")
      out += '&';
    else if (ent == "quot")
      out += '"';
    else if (ent == "apos")
      out += '\'';
    else if (!ent.empty() && ent[0] == '#') {
      std::string num(ent.substr(1));
      unsigned long cp = (num[0] == 'x' || num[0] == 'X') ? strtoul(num.c_str() + 1, nullptr, 16)
                                                           : strtoul(num.c_str(), nullptr, 10);
      append_utf8(out, cp);
    } else {
      out.append(s.substr(i, semi - i + 1));
    }
    i = semi;
  }
  return out;
}

std::string xml_escape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (char c : s) {
    switch (c) {
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '&':
        out += "&amp;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '\'':
        out += "&apos;";
        break;
      default:
        out += c;
    }
  }
  return out;
}

bool xml_find(std::string_view doc, std::string_view name, XmlElement &out, size_t &pos) {
  size_t i = pos;
  while (true) {
    size_t lt = doc.find('<', i);
    if (lt == std::string_view::npos)
      return false;
    if (size_t s = skip_special(doc, lt)) {
      i = s;
      continue;
    }
    if (lt + 1 < doc.size() && doc[lt + 1] == '/') {
      i = lt + 2;
      continue;
    }
    Tag t;
    if (!parse_start_tag(doc, lt, t))
      return false;
    if (local_name(t.qname) != name) {
      i = t.end;
      continue;
    }
    out = XmlElement{};
    out.name = std::string(name);
    parse_attrs(doc.substr(t.attrs_begin, t.attrs_end - t.attrs_begin), out.attrs);
    if (t.self_closing) {
      out.inner = std::string_view();
    } else {
      size_t close_end = 0;
      size_t close = find_close(doc, t.end, t.qname, close_end);
      if (close == std::string_view::npos)
        return false;
      out.inner = doc.substr(t.end, close - t.end);
    }
    pos = t.end;
    return true;
  }
}

bool xml_first(std::string_view doc, std::string_view name, XmlElement &out) {
  size_t pos = 0;
  return xml_find(doc, name, out, pos);
}

std::string xml_text(std::string_view doc, std::string_view name) {
  XmlElement e;
  return xml_first(doc, name, e) ? e.text() : std::string();
}

bool xml_next_child(std::string_view doc, XmlElement &out, size_t &pos) {
  size_t i = pos;
  while (true) {
    size_t lt = doc.find('<', i);
    if (lt == std::string_view::npos)
      return false;
    if (size_t s = skip_special(doc, lt)) {
      i = s;
      continue;
    }
    if (lt + 1 < doc.size() && doc[lt + 1] == '/') {
      i = lt + 2;  // stray end tag
      continue;
    }
    Tag t;
    if (!parse_start_tag(doc, lt, t))
      return false;
    out = XmlElement{};
    out.name = std::string(local_name(t.qname));
    parse_attrs(doc.substr(t.attrs_begin, t.attrs_end - t.attrs_begin), out.attrs);
    if (t.self_closing) {
      pos = t.end;
    } else {
      size_t close_end = 0;
      size_t close = find_close(doc, t.end, t.qname, close_end);
      if (close == std::string_view::npos)
        return false;
      out.inner = doc.substr(t.end, close - t.end);
      pos = close_end;
    }
    return true;
  }
}

std::vector<XmlElement> xml_children(std::string_view doc) {
  std::vector<XmlElement> out;
  XmlElement e;
  for (size_t pos = 0; xml_next_child(doc, e, pos);)
    out.push_back(std::move(e));
  return out;
}

}  // namespace sonos_core
