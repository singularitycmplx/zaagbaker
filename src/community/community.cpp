#include "community/community.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>

#include "community/session_store.h"
#include "public.sdk/source/vst/moduleinfo/json.h"

namespace zaagbaker::community {
namespace {

constexpr std::size_t kListLimit = 1u << 20, kPresetLimit = 256u << 10, kPreviewLimit = 8u << 20;
constexpr char kOffline[] = "Can't reach the community. Your installed presets still work.";

// The answer's JSON, parsed. Nesting is limited first: the parser is recursive.
class Json {
 public:
  explicit Json(const std::string& text) {
    int depth = 0;
    bool quoted = false, escape = false;
    for (const char c : text) {
      if (quoted) {
        if (escape) escape = false;
        else if (c == '\\') escape = true;
        else if (c == '"') quoted = false;
      } else if (c == '"') quoted = true;
      else if (c == '{' || c == '[') {
        if (++depth > 16) return;
      } else if (c == '}' || c == ']') --depth;
    }
    if (!quoted && depth == 0) root_.reset(json_parse(text.data(), text.size()));
  }
  json_value_s* root() const { return root_.get(); }

 private:
  struct Free {
    void operator()(json_value_s* v) const { std::free(v); }
  };
  std::unique_ptr<json_value_s, Free> root_;
};

json_value_s* member(json_value_s* value, const char* key) {
  auto* object = value ? json_value_as_object(value) : nullptr;
  if (!object) return nullptr;
  for (auto* e = object->start; e; e = e->next)
    if (std::string_view(e->name->string, e->name->string_size) == key) return e->value;
  return nullptr;
}

std::string text(json_value_s* value, const char* key, std::size_t limit = 2048) {
  json_value_s* v = member(value, key);
  auto* s = v ? json_value_as_string(v) : nullptr;
  return s && s->string_size <= limit ? std::string(s->string, s->string_size) : std::string();
}

long long number(json_value_s* value, const char* key, long long fallback = 0) {
  json_value_s* v = member(value, key);
  auto* n = v ? json_value_as_number(v) : nullptr;
  if (!n || n->number_size > 18) return fallback;
  return std::atoll(std::string(n->number, n->number_size).c_str());
}

bool truth(json_value_s* value, const char* key) {
  json_value_s* v = member(value, key);
  return v && json_value_is_true(v);
}

template <typename F>
void each(json_value_s* value, const char* key, std::size_t limit, F f) {
  json_value_s* v = member(value, key);
  auto* array = v ? json_value_as_array(v) : nullptr;
  if (!array) return;
  std::size_t n = 0;
  for (auto* e = array->start; e && n < limit; e = e->next, ++n) f(e->value);
}

std::vector<uint8_t> from_base64(const std::string& in) {
  std::vector<uint8_t> out;
  uint32_t bits = 0;
  int have = 0;
  for (const char c : in) {
    int v;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
    else if (c >= '0' && c <= '9') v = c - '0' + 52;
    else if (c == '+') v = 62;
    else if (c == '/') v = 63;
    else break;
    bits = (bits << 6 | static_cast<uint32_t>(v)) & 0xFFFFFF;
    have += 6;
    if (have >= 8) {
      have -= 8;
      out.push_back(static_cast<uint8_t>(bits >> have));
    }
  }
  return out;
}

std::string to_base64(const std::vector<uint8_t>& in) {
  static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (std::size_t i = 0; i < in.size(); i += 3) {
    const std::size_t left = in.size() - i;
    const uint32_t v = in[i] << 16 | (left > 1 ? in[i + 1] << 8 : 0) | (left > 2 ? in[i + 2] : 0);
    out += kDigits[v >> 18];
    out += kDigits[v >> 12 & 63];
    out += left > 1 ? kDigits[v >> 6 & 63] : '=';
    out += left > 2 ? kDigits[v & 63] : '=';
  }
  return out;
}

std::string quoted(const std::string& s) {
  std::string out = "\"";
  for (const char c : s) {
    const auto u = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') (out += '\\') += c;
    else if (u < 0x20) {
      static constexpr char kHex[] = "0123456789abcdef";
      out += "\\u00";
      out += kHex[u >> 4];
      out += kHex[u & 15];
    } else out += c;
  }
  return out + "\"";
}

std::string quoted_list(const std::vector<std::string>& items) {
  std::string out = "[";
  for (const std::string& s : items) out += (out.size() > 1 ? "," : "") + quoted(s);
  return out + "]";
}

std::string escaped(const std::string& s) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (const char c : s) {
    const auto u = static_cast<unsigned char>(c);
    if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '-' || u == '_' || u == '.')
      out += c;
    else ((out += '%') += kHex[u >> 4]) += kHex[u & 15];
  }
  return out;
}

std::string number_field(long long id) { return "\"id\":" + std::to_string(id); }

}  // namespace

bool parse_list(const std::string& body, List* out) {
  const Json json(body);
  if (!member(json.root(), "items")) return false;
  each(json.root(), "items", 100, [&](json_value_s* item) {
    Card c;
    c.id = number(item, "id");
    c.title = text(item, "title", 256);
    c.creator = text(item, "creator", 64);
    c.description = text(item, "description", 4096);
    each(item, "tags", 8, [&](json_value_s* tag) {
      if (auto* s = json_value_as_string(tag); s && s->string_size <= 32) c.tags.emplace_back(s->string, s->string_size);
    });
    c.ideal_note = static_cast<int>(std::clamp(number(item, "idealNote", -1), -1ll, 127ll));
    c.bpm = static_cast<int>(std::clamp(number(item, "bpm", 0), 0ll, 400ll));
    c.likes = static_cast<int>(std::clamp(number(item, "likes"), 0ll, 1000000000ll));
    c.downloads = static_cast<int>(std::clamp(number(item, "downloads"), 0ll, 1000000000ll));
    c.preview_ms = static_cast<int>(std::clamp(number(item, "previewMs"), 0ll, 60000ll));
    c.liked = truth(item, "liked");
    c.favorited = truth(item, "favorited");
    c.mine = truth(item, "mine");
    c.state = text(item, "state", 32);
    c.published = text(item, "published", 32);
    c.failure = text(item, "failure", 400);
    c.folder = text(item, "folder", 160);
    c.url = text(item, "url", 512);
    c.shape = from_base64(text(item, "peaks", 1024));
    if (c.id > 0 && !c.title.empty()) out->items.push_back(std::move(c));
  });
  out->more = truth(json.root(), "more");
  if (json_value_s* quota = member(json.root(), "quota")) {
    auto bound = [](long long v) { return static_cast<int>(std::clamp(v, 0ll, 1000000ll)); };
    json_value_s* mine = member(quota, "private");
    json_value_s* shared = member(quota, "public");
    if (mine) out->private_used = bound(number(mine, "used")), out->private_max = bound(number(mine, "max"));
    if (shared) out->public_used = bound(number(shared, "used")), out->public_max = bound(number(shared, "max"));
  }
  each(json.root(), "folders", 100, [&](json_value_s* folder) {
    FolderCount f;
    f.name = text(folder, "name", 160);
    f.count = static_cast<int>(std::clamp(number(folder, "count"), 0ll, 1000000ll));
    out->folders.push_back(std::move(f));
  });
  return true;
}

Community::Community(std::shared_ptr<Transport> transport, std::string base_url, std::filesystem::path state_file)
    : transport_(std::move(transport)), base_(std::move(base_url)), state_file_(std::move(state_file)) {
  if (!state_file_.empty()) installation_id_ = installation_id(state_file_.parent_path() / "community-installation-id");
  reload_session();
}

void Community::reload_session() {
  if (state_file_.empty()) return;
  Session saved = load_session(state_file_, base_);
  const bool is_guest = saved.token.empty();
  if (is_guest) saved = load_session(state_file_.parent_path() / "community-guest-session", base_);
  if (saved.token == token_ && guest_ == is_guest) return;
  ++session_generation_;
  ++sequence_;
  token_ = saved.token;
  guest_ = is_guest;
  username_ = is_guest ? std::string{} : saved.username;
  clear_access("Your community session changed. Try again.");
  shown_ = false;
  list_ = List{};
  tags_.clear();
  touch();
}

void Community::set_session(const std::string& username, const std::string& token) {
  ++session_generation_;
  ++sequence_;
  list_ = List{};
  tags_.clear();
  username_ = username;
  guest_ = false;
  token_ = token;
  clear_access("Your community session changed. Try again.");
  if (!state_file_.empty()) save_session(state_file_, {base_, username_, token_});
  refresh_access();
  touch();
}

// The service no longer accepts this sign-in. Another instance may have made a newer one.
void Community::forget_session(const std::string& stale) {
  if (stale != token_) return;
  const auto file = guest_ ? state_file_.parent_path() / "community-guest-session" : state_file_;
  if (!state_file_.empty() && load_session(file, base_).token == stale) remove_session(file);
  token_.clear();
  username_.clear();
  ++session_generation_;
  ++sequence_;
  list_ = List{};
  tags_.clear();
  clear_access("Your sign-in has ended. Sign in again.");
  reload_session();
  touch();
}

void Community::poll(double now) {
  now_ = now;
  if (!transport_) return;
  transport_->poll();
  if (token_.empty() && !starting_guest_ && now_ >= access_retry_) start_guest();
  if (!token_.empty() && refreshing_session_.empty() && now_ >= access_retry_ &&
      (access_token_.empty() || now_ >= access_renew_)) refresh_access();
  // A preview being rendered appears by itself.
  if (shown_ && refresh_at_ > 0 && now_ >= refresh_at_ && !list_.loading) {
    refresh_at_ = 0;
    fetch(0);
  }
}

void Community::start_guest() {
  if (!transport_ || installation_id_.empty() || starting_guest_) return;
  starting_guest_ = true;
  const unsigned attempt = session_generation_;
  call(true, "guest.start", "", "{}", 65536, [this, attempt](int, const std::string& body, const std::string& error) {
    starting_guest_ = false;
    if (attempt != session_generation_ || !token_.empty()) return;
    const Json json(body);
    const std::string token = text(json.root(), "token", 64);
    if (!error.empty() || token.size() != 64 || token.find_first_not_of("0123456789abcdef") != std::string::npos) {
      access_retry_ = now_ + 15;
      return;
    }
    token_ = token;
    guest_ = true;
    if (!state_file_.empty()) save_session(state_file_.parent_path() / "community-guest-session", {base_, "guest", token});
    refresh_access();
    if (shown_) refresh();
    touch();
  });
}

void Community::call(bool post, const std::string& route, const std::string& query, const std::string& body,
                     std::size_t limit, Answer answer) {
  call_with_retry(post, route, query, body, limit, std::move(answer), 1);
}

void Community::clear_access(const std::string& error) {
  access_token_.clear();
  refreshing_session_.clear();
  access_expires_ = access_renew_ = access_retry_ = 0;
  auto pending = std::move(pending_access_);
  pending_access_.clear();
  for (auto& item : pending) item.answer(401, {}, error);
}

void Community::refresh_access() {
  if (!transport_ || token_.empty() || !refreshing_session_.empty()) return;
  const std::string session = token_;
  refreshing_session_ = session;
  call_with_retry(true, "session.refresh", "", "{}", 65536,
    [this, session](int, const std::string& body, const std::string& error) {
      if (refreshing_session_ != session || token_ != session) return;
      refreshing_session_.clear();
      std::string why = error;
      if (why.empty()) {
        const Json json(body);
        const std::string access = text(json.root(), "accessToken", 64);
        const long long seconds = number(json.root(), "expiresIn");
        const bool valid = access.size() == 64 && std::all_of(access.begin(), access.end(), [](char c) {
          return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
        if (!valid || seconds < 60 || seconds > 1500) why = "The community service sent an invalid session.";
        else {
          access_token_ = access;
          access_expires_ = now_ + static_cast<double>(seconds);
          access_renew_ = now_ + std::min(1200.0, seconds * 0.8);
          access_retry_ = 0;
        }
      }
      if (!why.empty()) access_retry_ = now_ + 15.0;
      auto pending = std::move(pending_access_);
      pending_access_.clear();
      for (auto& item : pending) {
        if (!why.empty()) item.answer(0, {}, why);
        else call_with_retry(item.post, item.route, item.query, item.body, item.limit, std::move(item.answer), item.retries);
      }
      touch();
    }, 0);
}

void Community::call_with_retry(bool post, const std::string& route, const std::string& query, const std::string& body,
                                std::size_t limit, Answer answer, int retries) {
  if (!transport_) {
    answer(0, {}, "The community is not available here.");
    return;
  }
  const bool protected_route = route == "presets" || route == "preset" || route == "tags" || route == "profile" ||
      route == "download" || route == "preview" || route == "publish" || route == "save" || route == "share" ||
      route == "move" || route == "folder.make" || route == "folder.remove" || route == "edit" ||
      route == "unpublish" || route == "republish" || route == "delete" || route == "retry" ||
      route == "like" || route == "favorite" || route == "report";
  if (protected_route) {
    if (token_.empty()) { answer(401, {}, "Sign in to use the community."); return; }
    if (access_token_.empty() || now_ >= access_expires_) {
      pending_access_.push_back({post, route, query, body, limit, std::move(answer), retries});
      refresh_access();
      return;
    }
  }
  Request request;
  request.post = post;
  request.url = base_ + "/api.php?r=" + route + query;
  request.body = body;
  request.token = protected_route ? access_token_ : token_;
  request.installation_id = installation_id_;
  request.limit = limit;
  const std::string used = request.token;
  const std::string session = token_;
  transport_->send(std::move(request), [this, used, session, post, route, query, body, limit, protected_route, retries,
                                        answer = std::move(answer)](Response r) mutable {
    if (protected_route && session != token_) {
      answer(401, {}, "Your community session changed. Try again.");
      return;
    }
    std::string error;
    if (r.status < 200 || r.status >= 300) {
      if (r.status == 0) error = kOffline;
      else {
        const Json json(r.body);
        error = text(json.root(), "message", 600);
        const std::string code = text(json.root(), "error", 40);
        if (r.status == 401 && code == "session_expired" && !protected_route) forget_session(used);
        if (r.status == 401 && code == "access_expired" && protected_route && retries > 0 && !token_.empty()) {
          if (used == access_token_) access_token_.clear();
          call_with_retry(post, route, query, body, limit, std::move(answer), retries - 1);
          return;
        }
        if (error.empty()) error = "The community service answered with an error (" + std::to_string(r.status) + ").";
        // The service knows a request this plugin does not: the plugin is out of date.
        if (code == "unknown_route") error += std::string(" Download the newest version at: ") + kNewestVersionUrl;
      }
    }
    answer(r.status, r.body, error);
    touch();
  });
}

void Community::sign_in(const std::string& username, const std::string& password, bool create, Done done) {
  const unsigned attempt = ++session_generation_;
  ++sequence_;
  const std::string body = "{\"username\":" + quoted(username) + ",\"password\":" + quoted(password) + "}";
  // A sign-in does not send the previous one.
  token_.clear();
  username_.clear();
  guest_ = false;
  list_ = List{};
  tags_.clear();
  clear_access("Signing in again.");
  call(true, create ? "register" : "login", "", body, 65536,
       [this, done, attempt](int, const std::string& answer, const std::string& error) {
         if (attempt != session_generation_) { done("Sign-in was cancelled."); return; }
         std::string why = error;
         if (why.empty()) {
           const Json json(answer);
           const std::string token = text(json.root(), "token", 64);
           const std::string name = text(member(json.root(), "user"), "username", 32);
           if (token.size() == 64 && !name.empty()) {
             set_session(name, token);
             if (shown_) refresh();
           } else {
             why = "The community service sent an unreadable answer.";
           }
         }
         done(why);
       });
  touch();
}

void Community::sign_out() {
  if (!signed_in()) return;
  call(true, "logout", "", "{}", 65536, [](int, const std::string&, const std::string&) {});
  if (!state_file_.empty()) remove_session(state_file_);
  token_.clear();
  username_.clear();
  ++session_generation_;
  ++sequence_;
  tags_.clear();
  clear_access("Signed out.");
  if (personal(query_.feed)) query_.feed = Feed::Trending;
  if (shown_) refresh();
  touch();
}

void Community::change_password(const std::string& current, const std::string& next, Done done) {
  call(true, "account.password", "", "{\"current\":" + quoted(current) + ",\"new\":" + quoted(next) + "}", 65536,
       [this, done](int, const std::string& answer, const std::string& error) {
         if (error.empty()) {
           const Json json(answer);
           const std::string token = text(json.root(), "token", 64);
            if (token.size() == 64) {
              set_session(username_, token);
              if (shown_) refresh();
            }
         }
         done(error);
       });
}

void Community::delete_account(const std::string& password, Done done) {
  call(true, "account.delete", "", "{\"password\":" + quoted(password) + "}", 65536,
       [this, done](int, const std::string&, const std::string& error) {
         if (error.empty()) {
           if (!state_file_.empty()) remove_session(state_file_);
            token_.clear();
            username_.clear();
            clear_access("Your account was deleted.");
           query_.feed = Feed::Trending;
           if (shown_) refresh();
         }
         done(error);
       });
}

void Community::show(const Query& query) {
  if (shown_ && query == query_) return;
  query_ = query;
  shown_ = true;
  refresh();
}

void Community::refresh() {
  ++sequence_;  // invalidate responses from the previous query, including on sign-out
  shown_ = true;
  list_ = List{};
  refresh_at_ = 0;
  if (!signed_in() && (token_.empty() || (query_.feed != Feed::Trending && query_.feed != Feed::Top))) {
    list_.loaded = true;
    touch();
    return;
  }
  fetch(0);
  if (tags_.empty())
    call(false, "tags", "", "", 65536, [this](int, const std::string& answer, const std::string& error) {
      if (!error.empty()) return;
      const Json json(answer);
      tags_.clear();
      each(json.root(), "tags", 20, [&](json_value_s* tag) {
        if (auto* s = json_value_as_string(tag); s && s->string_size <= 32) tags_.emplace_back(s->string, s->string_size);
      });
    });
}

void Community::load_more() {
  if (list_.loading || !list_.more) return;
  fetch(list_.page + 1);
}

void Community::fetch(int page) {
  std::string query = "&page=" + std::to_string(page);
  query += std::string("&sort=") + (query_.feed == Feed::Trending ? "trending" : query_.feed == Feed::Top ? "top" : "new");
  if (query_.feed == Feed::Mine && !username_.empty()) query += "&creator=" + escaped(username_);
  if (query_.feed == Feed::Favorites) query += "&favorites=1";
  if (query_.feed == Feed::Library) {
    query += "&library=1";
    if (!query_.folder.empty()) query += "&folder=" + escaped(query_.folder);
  }
  if (!query_.search.empty()) query += "&q=" + escaped(query_.search);
  if (!query_.tag.empty()) query += "&tag=" + escaped(query_.tag);
  if (!query_.creator.empty() && query_.feed != Feed::Mine) query += "&creator=" + escaped(query_.creator);
  list_.loading = true;
  list_.error.clear();
  touch();
  const unsigned wanted = ++sequence_;
  call(false, "presets", query, "", kListLimit,
       [this, wanted, page](int, const std::string& answer, const std::string& error) {
         if (wanted != sequence_) return;  // another list has been asked for since
         List next;
         std::string why = error;
         if (why.empty() && !parse_list(answer, &next)) why = "The community service sent an unreadable answer.";
         list_.loading = false;
         list_.loaded = true;
         if (!why.empty()) {
           list_.error = why;
           return;
         }
         if (page == 0) list_.items.clear();
         for (Card& card : next.items)
           if (!find(card.id)) list_.items.push_back(std::move(card));
         if (next.private_used >= 0 || next.public_used >= 0) {
           list_.private_used = next.private_used, list_.private_max = next.private_max;
           list_.public_used = next.public_used, list_.public_max = next.public_max;
         }
         list_.folders = std::move(next.folders);
         list_.more = next.more;
         list_.page = page;
         refresh_at_ = 0;
         for (const Card& card : list_.items)
           if (card.state == "processing") refresh_at_ = now_ + 4.0;
       });
}

const Card* Community::find(long long id) const {
  for (const Card& c : list_.items)
    if (c.id == id) return &c;
  return nullptr;
}

void Community::command(const std::string& route, const std::string& body, Done done, bool reload) {
  call(true, route, "", body, 65536, [this, done, reload](int, const std::string&, const std::string& error) {
    if (error.empty() && reload && shown_) refresh();
    done(error);
  });
}

void Community::like(long long id, bool value, Done done) {
  call(true, "like", "", "{" + number_field(id) + ",\"value\":" + (value ? "true" : "false") + "}", 65536,
       [this, id, value, done](int, const std::string& answer, const std::string& error) {
         if (error.empty()) {
           const Json json(answer);
           for (Card& c : list_.items)
             if (c.id == id) {
               c.liked = value;
               c.likes = static_cast<int>(number(json.root(), "likes", c.likes));
             }
         }
         done(error);
       });
}

void Community::favorite(long long id, bool value, Done done) {
  call(true, "favorite", "", "{" + number_field(id) + ",\"value\":" + (value ? "true" : "false") + "}", 65536,
       [this, id, value, done](int, const std::string&, const std::string& error) {
         if (error.empty()) {
           for (Card& c : list_.items)
             if (c.id == id) c.favorited = value;
           if (!value && query_.feed == Feed::Favorites) refresh();
         }
         done(error);
       });
}

void Community::report(long long id, bool creator, const std::string& reason, Done done) {
  command("report", "{" + number_field(id) + ",\"creator\":" + (creator ? "true" : "false") + ",\"reason\":" + quoted(reason) + "}",
          std::move(done), false);
}

void Community::publish(const std::string& title, const std::string& description, const std::vector<std::string>& tags,
                        const std::vector<uint8_t>& file, Done done) {
  tags_.clear();
  command("publish",
          "{\"title\":" + quoted(title) + ",\"description\":" + quoted(description) + ",\"tags\":" + quoted_list(tags) +
              ",\"file\":\"" + to_base64(file) + "\"}",
          std::move(done), false);
}

void Community::save(const std::string& title, const std::string& folder, const std::vector<uint8_t>& file, Done done) {
  command("save",
          "{\"title\":" + quoted(title) + ",\"folder\":" + quoted(folder) + ",\"file\":\"" + to_base64(file) + "\"}",
          std::move(done), true);
}

void Community::share_copy(long long id, const std::string& title, const std::string& description,
                           const std::vector<std::string>& tags, Done done) {
  tags_.clear();
  command("share",
          "{" + number_field(id) + ",\"title\":" + quoted(title) + ",\"description\":" + quoted(description) +
              ",\"tags\":" + quoted_list(tags) + "}",
          std::move(done), false);
}

void Community::move(long long id, const std::string& folder, Done done) {
  command("move", "{" + number_field(id) + ",\"folder\":" + quoted(folder) + "}", std::move(done), true);
}

void Community::make_folder(const std::string& name, Done done) {
  command("folder.make", "{\"name\":" + quoted(name) + "}", std::move(done), true);
}

void Community::remove_folder(const std::string& name, Done done) {
  command("folder.remove", "{\"name\":" + quoted(name) + "}", std::move(done), true);
}

void Community::edit(long long id, const std::string& title, const std::string& description,
                     const std::vector<std::string>& tags, Done done) {
  tags_.clear();
  command("edit",
          "{" + number_field(id) + ",\"title\":" + quoted(title) + ",\"description\":" + quoted(description) +
              ",\"tags\":" + quoted_list(tags) + "}",
          std::move(done), true);
}

void Community::change(long long id, const std::string& action, Done done) {
  command(action, "{" + number_field(id) + "}", std::move(done), true);
}

void Community::download(long long id, File done) {
  call(false, "download", "&id=" + std::to_string(id), "", kPresetLimit,
       [done](int, const std::string& body, const std::string& error) { done(error.empty() ? body : std::string(), error); });
}

void Community::preview(long long id, File done) {
  call(false, "preview", "&id=" + std::to_string(id), "", kPreviewLimit,
       [done](int, const std::string& body, const std::string& error) { done(error.empty() ? body : std::string(), error); });
}

}  // namespace zaagbaker::community
