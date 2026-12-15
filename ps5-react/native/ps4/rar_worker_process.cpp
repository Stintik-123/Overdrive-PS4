#include "archives.hpp"
#include "../rar_worker/worker_io.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace worker {
int inprocess_entry();
}

namespace {
constexpr auto read_wait = std::chrono::milliseconds(250);
constexpr auto shutdown_wait = std::chrono::milliseconds(5000);

struct Channel {
  std::mutex mutex;
  std::condition_variable wake;
  std::string to_worker, from_worker;
  bool to_worker_open = true, worker_done = false;
};

std::mutex guard;
std::map<int, std::unique_ptr<Channel>> channels;
std::map<int, std::thread> workers;
std::vector<std::thread> stranded_threads;
std::vector<std::unique_ptr<Channel>> stranded_channels;
int next_handle = 1;
thread_local Channel* current = nullptr;

long channel_read(char* data, size_t size) {
  Channel* channel = current;
  if (!channel || !size) return 0;
  std::unique_lock lock(channel->mutex);
  channel->wake.wait(lock, [&] { return !channel->to_worker.empty() || !channel->to_worker_open; });
  if (channel->to_worker.empty()) return 0;
  data[0] = channel->to_worker.front();
  channel->to_worker.erase(channel->to_worker.begin());
  return 1;
}

long channel_write(const char* data, size_t size) {
  Channel* channel = current;
  if (!channel) return -1;
  {
    std::lock_guard lock(channel->mutex);
    channel->from_worker.append(data, size);
  }
  channel->wake.notify_all();
  return static_cast<long>(size);
}

int channel_stdin_poll() {
  Channel* channel = current;
  if (!channel) return -1;
  std::lock_guard lock(channel->mutex);
  if (!channel->to_worker.empty()) return 1;
  return channel->to_worker_open ? 0 : 1;
}

Channel* find(int handle) {
  std::lock_guard lock(guard);
  const auto held = channels.find(handle);
  return held == channels.end() ? nullptr : held->second.get();
}
} // namespace

int archives::start_rar_worker(const std::string& request, std::string& error) {
  worker::io_read = &channel_read;
  worker::io_write = &channel_write;
  worker::io_stdin_poll = &channel_stdin_poll;
  int handle = 0;
  Channel* channel = nullptr;
  {
    std::lock_guard lock(guard);
    handle = next_handle++;
    channel = channels[handle].get();
    channel->to_worker = request;
  }
  try {
    std::lock_guard lock(guard);
    workers.emplace(handle, std::thread([channel] {
      current = channel;
      worker::inprocess_entry();
      std::lock_guard done_lock(channel->mutex);
      channel->worker_done = true;
      channel->wake.notify_all();
    }));
  } catch (const std::system_error& e) {
    std::lock_guard lock(guard);
    channels.erase(handle);
    error = e.what();
    return -1;
  }
  return handle;
}

long archives::read_rar_worker(int handle, char* data, std::size_t size) {
  Channel* channel = find(handle);
  if (!channel) return -1;
  std::unique_lock lock(channel->mutex);
  channel->wake.wait_for(lock, read_wait, [&] { return !channel->from_worker.empty() || channel->worker_done; });
  if (channel->from_worker.empty()) return channel->worker_done ? 0 : -1;
  const std::size_t count = std::min(size, channel->from_worker.size());
  std::memcpy(data, channel->from_worker.data(), count);
  channel->from_worker.erase(0, count);
  return static_cast<long>(count);
}

void archives::cancel_rar_worker(int handle) {
  Channel* channel = find(handle);
  if (!channel) return;
  {
    std::lock_guard lock(channel->mutex);
    channel->to_worker += "cancel\n";
  }
  channel->wake.notify_all();
}

void archives::close_rar_worker(int handle) {
  Channel* channel = find(handle);
  if (!channel) return;
  {
    std::lock_guard lock(channel->mutex);
    channel->to_worker_open = false;
  }
  channel->wake.notify_all();
  std::unique_lock lock(channel->mutex);
  const bool stopped = channel->wake.wait_for(lock, shutdown_wait, [&] { return channel->worker_done; });
  lock.unlock();
  std::lock_guard list_lock(guard);
  const auto pending = workers.find(handle);
  if (pending == workers.end()) return;
  if (stopped) {
    pending->second.join();
    workers.erase(pending);
    channels.erase(handle);
  } else {
    stranded_threads.push_back(std::move(pending->second));
    workers.erase(pending);
    stranded_channels.push_back(std::move(channels[handle]));
    channels.erase(handle);
  }
}
