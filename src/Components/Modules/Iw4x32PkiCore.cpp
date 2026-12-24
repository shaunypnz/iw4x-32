// IW4x-32: the PKI certificate core (see Iw4x32PkiCore.hpp and iw4x32/reference/pki.md). No engine
// symbols: iw4x32/tools/pki_core_selftest.cpp builds this same file on the host.

#include "Iw4x32PkiCore.hpp"

#include <tomcrypt.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>

namespace Components
{
  namespace Iw4x32Pki
  {
    namespace
    {
      constexpr std::string_view ROOT_SERIAL = "0000000000000000";

      // ---- one JSON value: the PKI only ever writes strings, small integers and string arrays

      struct Value
      {
        enum class Type { String, Int, StringArray } T = Type::String;
        std::string S;
        long long I = 0;
        std::vector<std::string> A;
      };

      using Object = std::map<std::string, Value>; // std::map: keys come out sorted, as canonical JSON wants

      struct Reader
      {
        std::string_view In;
        std::size_t At = 0;

        bool Eat(char c)
        {
          if (At < In.size() && In[At] == c)
          {
            ++At;
            return true;
          }
          return false;
        }

        static void PutUtf8(std::string& out, std::uint32_t cp)
        {
          if (cp < 0x80)
          {
            out += static_cast<char>(cp);
          }
          else if (cp < 0x800)
          {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
          }
          else if (cp < 0x10000)
          {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
          }
          else
          {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
          }
        }

        bool Hex4(std::uint32_t& v)
        {
          if (At + 4 > In.size()) return false;
          v = 0;
          for (int i = 0; i < 4; ++i)
          {
            const char c = In[At++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return false;
          }
          return true;
        }

        bool String(std::string& out)
        {
          if (!Eat('"')) return false;
          out.clear();
          while (At < In.size())
          {
            const auto c = static_cast<unsigned char>(In[At++]);
            if (c == '"') return true;
            if (c < 0x20) return false; // a raw control character is not JSON
            if (c != '\\')
            {
              out += static_cast<char>(c);
              continue;
            }
            if (At >= In.size()) return false;
            const char e = In[At++];
            switch (e)
            {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u':
            {
              std::uint32_t cp = 0;
              if (!Hex4(cp)) return false;
              if (cp >= 0xD800 && cp < 0xDC00)
              {
                std::uint32_t lo = 0;
                if (!Eat('\\') || !Eat('u') || !Hex4(lo) || lo < 0xDC00 || lo >= 0xE000) return false;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              }
              else if (cp >= 0xDC00 && cp < 0xE000)
              {
                return false;
              }
              PutUtf8(out, cp);
              break;
            }
            default:
              return false;
            }
          }
          return false;
        }

        bool Int(long long& v)
        {
          const auto start = At;
          const bool neg = Eat('-');
          if (At >= In.size() || In[At] < '0' || In[At] > '9') return false;
          v = 0;
          int digits = 0;
          while (At < In.size() && In[At] >= '0' && In[At] <= '9')
          {
            if (++digits > 15) return false;
            v = v * 10 + (In[At++] - '0');
          }
          if (At < In.size() && (In[At] == '.' || In[At] == 'e' || In[At] == 'E')) return false; // no floats
          if (neg) v = -v;
          return At > start;
        }

        // a flat object: string keys -> string | integer | array of strings; anything else refused
        bool ObjectOf(Object& obj)
        {
          if (!Eat('{')) return false;
          if (Eat('}')) return true;
          for (;;)
          {
            std::string key;
            if (!String(key) || !Eat(':')) return false;
            Value v;
            if (At < In.size() && In[At] == '"')
            {
              v.T = Value::Type::String;
              if (!String(v.S)) return false;
            }
            else if (At < In.size() && In[At] == '[')
            {
              v.T = Value::Type::StringArray;
              ++At;
              if (!Eat(']'))
              {
                for (;;)
                {
                  std::string s;
                  if (!String(s)) return false;
                  v.A.push_back(std::move(s));
                  if (Eat(']')) break;
                  if (!Eat(',')) return false;
                }
              }
            }
            else
            {
              v.T = Value::Type::Int;
              if (!Int(v.I)) return false;
            }
            if (!obj.emplace(std::move(key), std::move(v)).second) return false; // duplicate key
            if (Eat('}')) return true;
            if (!Eat(',')) return false;
          }
        }
      };

      // Python's json.dumps(ensure_ascii=False) string form: the PKI tool's canonical bytes
      void WriteString(std::string& out, const std::string& s)
      {
        out += '"';
        for (const auto ch : s)
        {
          const auto c = static_cast<unsigned char>(ch);
          switch (c)
          {
          case '"': out += "\\\""; break;
          case '\\': out += "\\\\"; break;
          case '\n': out += "\\n"; break;
          case '\r': out += "\\r"; break;
          case '\t': out += "\\t"; break;
          case '\b': out += "\\b"; break;
          case '\f': out += "\\f"; break;
          default:
            if (c < 0x20)
            {
              char buf[8];
              std::snprintf(buf, sizeof(buf), "\\u%04x", c);
              out += buf;
            }
            else
            {
              out += ch;
            }
          }
        }
        out += '"';
      }

      std::string Canonical(const Object& obj)
      {
        std::string out = "{";
        bool first = true;
        for (const auto& [key, v] : obj)
        {
          if (!first) out += ',';
          first = false;
          WriteString(out, key);
          out += ':';
          switch (v.T)
          {
          case Value::Type::String: WriteString(out, v.S); break;
          case Value::Type::Int: out += std::to_string(v.I); break;
          case Value::Type::StringArray:
            out += '[';
            for (std::size_t i = 0; i < v.A.size(); ++i)
            {
              if (i) out += ',';
              WriteString(out, v.A[i]);
            }
            out += ']';
            break;
          }
        }
        out += '}';
        return out;
      }

      Error ParseCanonical(std::string_view json, Object& obj)
      {
        Reader r{json};
        if (!r.ObjectOf(obj) || r.At != json.size()) return Error::Json;
        if (Canonical(obj) != json) return Error::Canonical;
        return Error::Ok;
      }

      bool IsHex16(const std::string& s)
      {
        return s.size() == 16 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
      }

      bool ValidAddr(const std::string& addr)
      {
        const auto colon = addr.rfind(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 >= addr.size()) return false;
        const auto port = std::string_view(addr).substr(colon + 1);
        if (port.size() > 5 || !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
        const auto n = std::stoi(std::string(port));
        return n >= 1 && n <= 65535;
      }

      const Value* Get(const Object& obj, const char* key, Value::Type type)
      {
        const auto it = obj.find(key);
        if (it == obj.end() || it->second.T != type) return nullptr;
        return &it->second;
      }

      Error Fields(const Object& obj, Cert& cert)
      {
        static const std::set<std::string> known = {"v", "kind", "serial", "issuer", "pub", "name", "addr", "xuid", "role", "not_before", "not_after"};
        for (const auto& [key, v] : obj)
        {
          if (!known.contains(key)) return Error::Fields; // unknown fields are refused (pki.md)
        }

        const auto* kind = Get(obj, "kind", Value::Type::String);
        if (!kind || (kind->S != "intermediate" && kind->S != "server" && kind->S != "player")) return Error::Fields;
        cert.Kind = kind->S;

        const auto* v = Get(obj, "v", Value::Type::Int);
        if (!v || v->I != 1) return Error::Fields;
        cert.V = 1;

        const auto* serial = Get(obj, "serial", Value::Type::String);
        const auto* issuer = Get(obj, "issuer", Value::Type::String);
        const auto* name = Get(obj, "name", Value::Type::String);
        const auto* nb = Get(obj, "not_before", Value::Type::String);
        const auto* na = Get(obj, "not_after", Value::Type::String);
        if (!serial || !issuer || !name || !nb || !na) return Error::Fields;
        if (!IsHex16(serial->S) || !IsHex16(issuer->S) || name->S.empty()) return Error::Fields;
        if (!ValidTimestamp(nb->S) || !ValidTimestamp(na->S)) return Error::Fields;
        cert.Serial = serial->S;
        cert.Issuer = issuer->S;
        cert.Name = name->S;
        cert.NotBefore = nb->S;
        cert.NotAfter = na->S;

        const auto pubIt = obj.find("pub");
        if (pubIt != obj.end() || cert.Kind != "player")
        {
          const auto* pub = Get(obj, "pub", Value::Type::String);
          std::string raw;
          if (!pub || !B64uDecode(pub->S, raw) || raw.size() != 32) return Error::Fields;
          std::memcpy(cert.Pub.data(), raw.data(), 32);
          cert.HasPub = true;
        }

        if (cert.Kind == "server")
        {
          const auto* addr = Get(obj, "addr", Value::Type::String);
          if (!addr || !ValidAddr(addr->S)) return Error::Fields;
          cert.Addr = addr->S;
        }
        else if (obj.contains("addr"))
        {
          return Error::Fields;
        }

        if (cert.Kind == "player")
        {
          const auto* xuid = Get(obj, "xuid", Value::Type::String);
          if (!xuid || !IsHex16(xuid->S)) return Error::Xuid;
          const auto* role = Get(obj, "role", Value::Type::String);
          if (!role || (role->S != "admin" && role->S != "trusted")) return Error::Fields;
          cert.Xuid = xuid->S;
          cert.Role = role->S;
        }
        else if (obj.contains("xuid") || obj.contains("role"))
        {
          return Error::Fields;
        }
        return Error::Ok;
      }

      Error SplitWire(std::string_view wire, std::string& json, Signature& sig)
      {
        const auto dot = wire.find('.');
        if (dot == std::string_view::npos || dot == 0 || dot + 1 >= wire.size() || wire.find('.', dot + 1) != std::string_view::npos)
        {
          return Error::Format;
        }
        std::string rawSig;
        if (!B64uDecode(wire.substr(0, dot), json) || !B64uDecode(wire.substr(dot + 1), rawSig) || rawSig.size() != 64)
        {
          return Error::Format;
        }
        std::memcpy(sig.data(), rawSig.data(), 64);
        return Error::Ok;
      }

      Error Validity(const Cert& cert, std::string_view now)
      {
        // fixed-width UTC timestamps order as strings (pki.md "Certificate")
        if (now < cert.NotBefore) return Error::NotYetValid;
        if (now > cert.NotAfter) return Error::Expired;
        return Error::Ok;
      }

      std::once_flag HashOnce;
      int Sha512Index = -1;

      bool EnsureHash()
      {
        std::call_once(HashOnce, [] { Sha512Index = register_hash(&sha512_desc); });
        return Sha512Index >= 0;
      }
    }

    const char* ErrorName(const Error error)
    {
      switch (error)
      {
      case Error::Ok: return "ok";
      case Error::Format: return "format";
      case Error::Oversize: return "oversize";
      case Error::Json: return "json";
      case Error::Canonical: return "canonical";
      case Error::Fields: return "fields";
      case Error::Xuid: return "xuid";
      case Error::Kind: return "kind";
      case Error::Issuer: return "issuer";
      case Error::Signature: return "signature";
      case Error::NoRoot: return "root";
      case Error::Revoked: return "revoked";
      case Error::NotYetValid: return "not-yet-valid";
      case Error::Expired: return "expired";
      case Error::BadTime: return "time";
      case Error::Crypto: return "crypto";
      }
      return "unknown";
    }

    std::string B64uEncode(const std::uint8_t* data, const std::size_t size)
    {
      static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
      std::string out;
      out.reserve((size * 4 + 2) / 3);
      std::size_t i = 0;
      for (; i + 3 <= size; i += 3)
      {
        const std::uint32_t n = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
        out += alphabet[(n >> 18) & 63];
        out += alphabet[(n >> 12) & 63];
        out += alphabet[(n >> 6) & 63];
        out += alphabet[n & 63];
      }
      if (size - i == 1)
      {
        const std::uint32_t n = data[i] << 16;
        out += alphabet[(n >> 18) & 63];
        out += alphabet[(n >> 12) & 63];
      }
      else if (size - i == 2)
      {
        const std::uint32_t n = (data[i] << 16) | (data[i + 1] << 8);
        out += alphabet[(n >> 18) & 63];
        out += alphabet[(n >> 12) & 63];
        out += alphabet[(n >> 6) & 63];
      }
      return out;
    }

    bool B64uDecode(const std::string_view text, std::string& out)
    {
      out.clear();
      if (text.size() % 4 == 1) return false;
      std::uint32_t acc = 0;
      int bits = 0;
      for (const char c : text)
      {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '-') v = 62;
        else if (c == '_') v = 63;
        else return false; // padding, '+', '/', whitespace: not the PKI's form
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8)
        {
          bits -= 8;
          out += static_cast<char>((acc >> bits) & 0xFF);
        }
      }
      return (acc & ((1u << bits) - 1)) == 0; // the unused low bits of the last character are zero
    }

    bool Ed25519Verify(const PublicKey& pub, const std::string_view message, const Signature& sig)
    {
      if (!EnsureHash()) return false;
      curve25519_key key{};
      if (ed25519_import_raw(pub.data(), 32, PK_PUBLIC, &key) != CRYPT_OK) return false;
      int ok = 0;
      const auto rc = ed25519_verify(reinterpret_cast<const unsigned char*>(message.data()), static_cast<unsigned long>(message.size()),
                                     sig.data(), 64, &ok, &key);
      return rc == CRYPT_OK && ok == 1;
    }

    bool Ed25519Sign(const Seed& seed, const std::string_view message, Signature& sig)
    {
      if (!EnsureHash()) return false;
      curve25519_key key{};
      if (ed25519_import_raw(seed.data(), 32, PK_PRIVATE, &key) != CRYPT_OK) return false;
      unsigned long len = 64;
      const auto rc = ed25519_sign(reinterpret_cast<const unsigned char*>(message.data()), static_cast<unsigned long>(message.size()),
                                   sig.data(), &len, &key);
      zeromem(&key, sizeof(key));
      return rc == CRYPT_OK && len == 64;
    }

    bool Ed25519PublicFromSeed(const Seed& seed, PublicKey& pub)
    {
      if (!EnsureHash()) return false;
      curve25519_key key{};
      if (ed25519_import_raw(seed.data(), 32, PK_PRIVATE, &key) != CRYPT_OK) return false;
      std::memcpy(pub.data(), key.pub, 32);
      zeromem(&key, sizeof(key));
      return true;
    }

    Error DecodeCert(const std::string_view wire, Cert& cert, std::string& json, Signature& sig)
    {
      cert = Cert{};
      if (wire.size() > MAX_CERT_WIRE) return Error::Oversize;
      if (const auto e = SplitWire(wire, json, sig); e != Error::Ok) return e;
      Object obj;
      if (const auto e = ParseCanonical(json, obj); e != Error::Ok) return e;
      return Fields(obj, cert);
    }

    Error DecodeRevocation(const std::string_view wire, const std::vector<PublicKey>& roots, std::set<std::string>& serials)
    {
      serials.clear();
      std::string json;
      Signature sig{};
      if (const auto e = SplitWire(wire, json, sig); e != Error::Ok) return e;
      Object obj;
      if (const auto e = ParseCanonical(json, obj); e != Error::Ok) return e;
      for (const auto& [key, v] : obj)
      {
        if (key != "v" && key != "kind" && key != "serials" && key != "issued") return Error::Fields;
      }
      const auto* v = Get(obj, "v", Value::Type::Int);
      const auto* kind = Get(obj, "kind", Value::Type::String);
      const auto* list = Get(obj, "serials", Value::Type::StringArray);
      const auto* issued = Get(obj, "issued", Value::Type::String);
      if (!v || v->I != 1 || !kind || kind->S != "revoked" || !list || !issued || !ValidTimestamp(issued->S)) return Error::Fields;
      for (const auto& s : list->A)
      {
        if (!IsHex16(s)) return Error::Fields;
      }
      bool signedByRoot = false;
      for (const auto& root : roots)
      {
        if (Ed25519Verify(root, json, sig))
        {
          signedByRoot = true;
          break;
        }
      }
      if (!signedByRoot) return Error::Signature;
      serials.insert(list->A.begin(), list->A.end());
      return Error::Ok;
    }

    Error VerifyChain(const std::vector<PublicKey>& roots, const std::string_view intermediateWire, const std::string_view leafWire,
                      const std::string_view wantLeafKind, const std::string_view now, const std::set<std::string>& revoked,
                      Cert* leafOut, Cert* intermediateOut)
    {
      if (!ValidTimestamp(now)) return Error::BadTime;

      Cert inter, leaf;
      std::string interJson, leafJson;
      Signature interSig{}, leafSig{};
      if (const auto e = DecodeCert(intermediateWire, inter, interJson, interSig); e != Error::Ok) return e;
      if (const auto e = DecodeCert(leafWire, leaf, leafJson, leafSig); e != Error::Ok) return e;

      // the shape: one intermediate, signed by a root, then one leaf of the kind asked for
      if (inter.Kind != "intermediate" || leaf.Kind == "intermediate") return Error::Kind;
      if (!wantLeafKind.empty() && leaf.Kind != wantLeafKind) return Error::Kind;

      // intermediate: issued by the root (all-zero issuer), signed by one of the pinned root keys
      if (inter.Issuer != ROOT_SERIAL) return Error::Issuer;
      bool rooted = false;
      for (const auto& root : roots)
      {
        if (Ed25519Verify(root, interJson, interSig))
        {
          rooted = true;
          break;
        }
      }
      if (!rooted) return roots.empty() ? Error::NoRoot : Error::Signature;

      // leaf: names the intermediate as its issuer and carries its signature
      if (leaf.Issuer != inter.Serial) return Error::Issuer;
      if (!Ed25519Verify(inter.Pub, leafJson, leafSig)) return Error::Signature;

      if (revoked.contains(inter.Serial) || revoked.contains(leaf.Serial)) return Error::Revoked;
      if (const auto e = Validity(inter, now); e != Error::Ok) return e;
      if (const auto e = Validity(leaf, now); e != Error::Ok) return e;

      if (leafOut) *leafOut = leaf;
      if (intermediateOut) *intermediateOut = inter;
      return Error::Ok;
    }

    bool SplitChainFile(const std::string_view text, std::string& intermediateWire, std::string& leafWire)
    {
      std::vector<std::string> lines;
      std::string cur;
      for (const char c : text)
      {
        if (c == '\n' || c == '\r')
        {
          if (!cur.empty()) lines.push_back(std::move(cur));
          cur.clear();
        }
        else if (c != ' ' && c != '\t')
        {
          cur += c;
        }
      }
      if (!cur.empty()) lines.push_back(std::move(cur));
      if (lines.size() != 2) return false;
      intermediateWire = lines[0];
      leafWire = lines[1];
      return true;
    }

    std::string JoinChainToken(const std::string_view intermediateWire, const std::string_view leafWire)
    {
      std::string out(intermediateWire);
      out += ',';
      out += leafWire;
      return out;
    }

    bool SplitChainToken(const std::string_view token, std::string& intermediateWire, std::string& leafWire)
    {
      const auto comma = token.find(',');
      if (comma == std::string_view::npos || comma == 0 || comma + 1 >= token.size() || token.find(',', comma + 1) != std::string_view::npos)
      {
        return false;
      }
      intermediateWire = token.substr(0, comma);
      leafWire = token.substr(comma + 1);
      return true;
    }

    bool ParseKeyFile(const std::string_view text, std::array<std::uint8_t, 32>& key)
    {
      constexpr std::string_view magic = "iw4x32-ed25519-v1\n";
      if (text.substr(0, magic.size()) != magic) return false;
      auto body = text.substr(magic.size());
      while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' ')) body.remove_suffix(1);
      std::string raw;
      if (!B64uDecode(body, raw) || raw.size() != 32)
      {
        std::fill(raw.begin(), raw.end(), '\0');
        return false;
      }
      std::memcpy(key.data(), raw.data(), 32);
      std::fill(raw.begin(), raw.end(), '\0');
      return true;
    }

    bool ValidNonce(const std::string_view nonce)
    {
      if (nonce.size() < NONCE_MIN || nonce.size() > NONCE_MAX) return false;
      return std::all_of(nonce.begin(), nonce.end(), [](char c) { return c >= 0x21 && c <= 0x7e && c != '"' && c != '\\'; });
    }

    std::string IdentMessage(const std::string_view nonce, const std::string_view chainToken)
    {
      std::string out(IDENT_CONTEXT);
      out += nonce;
      out += '\n';
      out += chainToken;
      return out;
    }

    std::string UtcTimestamp(const long long unixSeconds)
    {
      const auto t = static_cast<std::time_t>(unixSeconds);
      std::tm tm{};
#ifdef _WIN32
      gmtime_s(&tm, &t);
#else
      gmtime_r(&t, &tm);
#endif
      char buf[32];
      std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
      return buf;
    }

    bool ValidTimestamp(const std::string_view ts)
    {
      // YYYY-MM-DDTHH:MM:SSZ
      if (ts.size() != 20) return false;
      for (std::size_t i = 0; i < ts.size(); ++i)
      {
        const char c = ts[i];
        switch (i)
        {
        case 4: case 7: if (c != '-') return false; break;
        case 10: if (c != 'T') return false; break;
        case 13: case 16: if (c != ':') return false; break;
        case 19: if (c != 'Z') return false; break;
        default: if (c < '0' || c > '9') return false;
        }
      }
      return true;
    }
  }
}
