#include "community/curl_transport.h"

#include <curl/curl.h>

#include "version.h"

namespace zaagbaker::community {
namespace {

constexpr std::size_t kThreads = 3;  // so that a preview does not wait behind a list

struct Sink {
  std::string* out;
  std::size_t limit;
};

std::size_t receive(char* data, std::size_t size, std::size_t count, void* to) {
  Sink& sink = *static_cast<Sink*>(to);
  if (size && count > (sink.limit - sink.out->size()) / size) return 0;
  sink.out->append(data, size * count);
  return size * count;
}

int progress(void* stop, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  return static_cast<std::atomic<bool>*>(stop)->load() ? 1 : 0;
}

}  // namespace

CurlTransport::CurlTransport(std::string ca_file) : ca_file_(std::move(ca_file)) {}

CurlTransport::~CurlTransport() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  wake_.notify_all();
  for (std::thread& t : threads_) t.join();
}

void CurlTransport::send(Request request, std::function<void(Response)> done) {
  static const bool ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
  std::lock_guard<std::mutex> lock(mutex_);
  if (!ready) {
    finished_.push_back({std::move(request), std::move(done), {}});
    return;
  }
  queued_.push_back({std::move(request), std::move(done), {}});
  while (threads_.size() < kThreads) threads_.emplace_back([this] { work(); });
  wake_.notify_one();
}

void CurlTransport::poll() {
  std::vector<Job> ready;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ready.swap(finished_);
  }
  for (Job& job : ready)
    if (job.done) job.done(std::move(job.response));
}

void CurlTransport::work() {
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      wake_.wait(lock, [this] { return stop_ || !queued_.empty(); });
      if (stop_) return;
      job = std::move(queued_.front());
      queued_.pop_front();
    }
    job.response = perform(job.request);
    std::lock_guard<std::mutex> lock(mutex_);
    finished_.push_back(std::move(job));
  }
}

Response CurlTransport::perform(const Request& request) {
  Response response;
  if (request.url.rfind("https://", 0) != 0) return response;
  CURL* c = curl_easy_init();
  if (!c) return response;
  curl_slist* headers = nullptr;
  if (request.post) {
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "Expect:");
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.body.size()));
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, request.body.data());
  }
  if (!request.token.empty()) headers = curl_slist_append(headers, ("Authorization: Bearer " + request.token).c_str());
  if (!request.installation_id.empty()) headers = curl_slist_append(headers, ("X-Zaagbaker-Installation: " + request.installation_id).c_str());
  const std::string agent = std::string("ZAAGBAKER/") + zaagbaker::kVersion;
  curl_easy_setopt(c, CURLOPT_USERAGENT, agent.c_str());
  curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(c, CURLOPT_URL, request.url.c_str());
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
#else
  curl_easy_setopt(c, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
#endif
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, 25000L);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  if (!ca_file_.empty()) curl_easy_setopt(c, CURLOPT_CAINFO, ca_file_.c_str());
  Sink sink{&response.body, request.limit};
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, receive);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
  curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress);
  curl_easy_setopt(c, CURLOPT_XFERINFODATA, &stop_);
  if (curl_easy_perform(c) == CURLE_OK) {
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    response.status = static_cast<int>(status);
  } else {
    response.body.clear();
  }
  curl_slist_free_all(headers);
  curl_easy_cleanup(c);
  return response;
}

}  // namespace zaagbaker::community
