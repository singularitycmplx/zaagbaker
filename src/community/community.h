// The community as the editor sees it: the signed-in account, the list being looked at, and the
// actions on presets. It speaks the service's JSON API through a Transport. All calls and
// callbacks are on the editor's thread.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "community/transport.h"

namespace zaagbaker::community {

inline constexpr const char* kServiceUrl = "https://singularitycmplx.com/apps/zaagbaker/community";
inline constexpr int kApiVersion = 1;
// Where the newest version of the plugin is, for a request the service does not know.
inline constexpr const char* kNewestVersionUrl = "https://singularitycmplx.com/zaagbaker/";

struct Card {
  long long id = 0;
  std::string title, creator, description;
  std::vector<std::string> tags;
  int ideal_note = -1;
  int bpm = 0;  // the preset's recommended tempo, or 0
  int likes = 0, downloads = 0, preview_ms = 0;
  bool liked = false, favorited = false, mine = false;
  std::string state, published, failure, url;
  std::string folder;          // the library folder of a private preset ("" at the top level)
  std::vector<uint8_t> shape;  // the preview's picture, 0..255 per stretch
};

// `Library` is the account's own private presets.
enum class Feed : uint8_t { Trending, New, Top, Favorites, Mine, Library };

// The lists that need an account.
inline bool personal(Feed feed) { return feed == Feed::Favorites || feed == Feed::Mine || feed == Feed::Library; }

// What a library query names the presets that are in no folder.
inline constexpr const char* kUnfiled = "/";

struct Query {
  Feed feed = Feed::Trending;
  std::string search, tag, creator;
  std::string folder;  // with the library: only this folder; kUnfiled for the ones in none
  bool operator==(const Query&) const = default;
};

struct FolderCount {
  std::string name;
  int count = 0;
};

struct List {
  // What the account holds against each limit, as the last personal list said. -1: not told.
  int private_used = -1, private_max = 0, public_used = -1, public_max = 0;
  std::vector<FolderCount> folders;  // the library's folders
  std::vector<Card> items;
  bool loading = false;  // the first page, or another one, is on its way
  bool loaded = false;   // an answer has come for this query
  bool more = false;
  std::string error;
  int page = 0;
};

// Empty on success, otherwise what to tell the user.
using Done = std::function<void(const std::string& error)>;
using File = std::function<void(std::string bytes, const std::string& error)>;

class Community {
 public:
  // `state_file` keeps the sign-in between sessions (empty: not kept).
  Community(std::shared_ptr<Transport> transport, std::string base_url, std::filesystem::path state_file);

  bool available() const { return transport_ != nullptr; }
  // Delivers answers; `now` in seconds.
  void poll(double now);
  // Changes whenever anything shown could have.
  unsigned revision() const { return revision_; }

  // ---- Account ----
  bool signed_in() const { return !token_.empty() && !guest_; }
  const std::string& username() const { return username_; }
  // Takes up a sign-in made by another instance.
  void reload_session();
  void sign_in(const std::string& username, const std::string& password, bool create, Done done);
  void sign_out();
  void change_password(const std::string& current, const std::string& next, Done done);
  void delete_account(const std::string& password, Done done);

  // ---- Lists ----
  void show(const Query& query);  // loads it if it is another one than shown
  void refresh();
  void load_more();
  const Query& query() const { return query_; }
  const List& list() const { return list_; }
  const Card* find(long long id) const;
  const std::vector<std::string>& tags() const { return tags_; }

  // ---- Presets ----
  void like(long long id, bool value, Done done);
  void favorite(long long id, bool value, Done done);
  // The preset, or with `creator` the account that shared it.
  void report(long long id, bool creator, const std::string& reason, Done done);
  void publish(const std::string& title, const std::string& description, const std::vector<std::string>& tags,
               const std::vector<uint8_t>& file, Done done);
  // Keeps a preset in the account's private library, in `folder` ("" for none).
  void save(const std::string& title, const std::string& folder, const std::vector<uint8_t>& file, Done done);
  // Shares a copy of a library preset; the private one stays.
  void share_copy(long long id, const std::string& title, const std::string& description,
                  const std::vector<std::string>& tags, Done done);
  void move(long long id, const std::string& folder, Done done);
  // Makes an empty library folder; removing one keeps its presets, in no folder.
  void make_folder(const std::string& name, Done done);
  void remove_folder(const std::string& name, Done done);
  void edit(long long id, const std::string& title, const std::string& description, const std::vector<std::string>& tags,
            Done done);
  // "unpublish", "republish", "retry" or "delete".
  void change(long long id, const std::string& action, Done done);
  void download(long long id, File done);
  void preview(long long id, File done);

 private:
  using Answer = std::function<void(int status, const std::string& body, const std::string& error)>;
  void call(bool post, const std::string& route, const std::string& query, const std::string& body, std::size_t limit,
             Answer answer);
  void call_with_retry(bool post, const std::string& route, const std::string& query, const std::string& body,
                       std::size_t limit, Answer answer, int retries);
  void refresh_access();
  void start_guest();
  void clear_access(const std::string& error);
  void command(const std::string& route, const std::string& body, Done done, bool reload);
  void fetch(int page);
  void set_session(const std::string& username, const std::string& token);
  void forget_session(const std::string& stale);
  void touch() { ++revision_; }

  std::shared_ptr<Transport> transport_;
  std::string base_;
  std::filesystem::path state_file_;
  std::string username_, token_, installation_id_;
  std::string access_token_, refreshing_session_;
  bool guest_ = false, starting_guest_ = false;
  double access_expires_ = 0.0, access_renew_ = 0.0, access_retry_ = 0.0;
  struct PendingAccess {
    bool post;
    std::string route, query, body;
    std::size_t limit;
    Answer answer;
    int retries;
  };
  std::vector<PendingAccess> pending_access_;
  Query query_;
  bool shown_ = false;
  List list_;
  std::vector<std::string> tags_;
  unsigned revision_ = 1, sequence_ = 0;
  unsigned session_generation_ = 0;
  double now_ = 0.0, refresh_at_ = 0.0;
};

// Reads the "items" of a list answer. False if the answer does not make sense.
bool parse_list(const std::string& body, List* out);

}  // namespace zaagbaker::community
