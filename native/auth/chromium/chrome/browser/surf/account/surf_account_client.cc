#include "chrome/browser/surf/account/surf_account_client.h"
#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include <fcntl.h>
#include <poll.h>
#include <algorithm>
#include <string_view>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace surf {
namespace {
base::DictValue Failure(const char *code) {
  return base::DictValue().Set("ok", false).Set("error", code);
}
// macOS has no pipe2. Its LaunchProcess spawns with POSIX_SPAWN_CLOEXEC_DEFAULT,
// so only fds_to_remap reach the helper even before FD_CLOEXEC is set here.
int CloexecPipe(int fds[2]) {
#if BUILDFLAG(IS_MAC)
  if (pipe(fds))
    return -1;
  if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) || fcntl(fds[1], F_SETFD, FD_CLOEXEC)) {
    close(fds[0]);
    close(fds[1]);
    return -1;
  }
  return 0;
#else
  return pipe2(fds, O_CLOEXEC);
#endif
}
base::DictValue Invoke(base::FilePath profile, base::DictValue request) {
  std::string input;
  if (!base::JSONWriter::Write(request, &input) || input.size() > 1048576)
    return Failure("request_too_large");
  base::FilePath directory;
  if (!base::PathService::Get(base::DIR_EXE, &directory))
    return Failure("account_helper_missing");
  base::FilePath helper = directory.AppendASCII("surf-auth-service");
  struct stat st{};
  if (lstat(helper.value().c_str(), &st) || !S_ISREG(st.st_mode) ||
      (st.st_mode & (S_IWGRP | S_IWOTH)) ||
      (st.st_uid != getuid() && st.st_uid != 0))
    return Failure("account_helper_missing_or_unsafe");
  int in[2], out[2];
  if (CloexecPipe(in))
    return Failure("account_pipe_failed");
  base::ScopedFD child_input(in[0]), parent_input(in[1]);
  if (CloexecPipe(out))
    return Failure("account_pipe_failed");
  base::ScopedFD parent_output(out[0]), child_output(out[1]);
  base::ScopedFD null_fd(open("/dev/null", O_RDWR | O_CLOEXEC));
  if (!null_fd.is_valid())
    return Failure("account_pipe_failed");
  base::CommandLine cmd(helper);
  cmd.AppendArg("--profile");
  cmd.AppendArgPath(profile);
  base::LaunchOptions options;
  options.fds_to_remap = {{child_input.get(), STDIN_FILENO},
                          {child_output.get(), STDOUT_FILENO},
                          {null_fd.get(), STDERR_FILENO}};
#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS)
  options.kill_on_parent_death = true;
#endif
  // macOS has no kill_on_parent_death. If the browser dies, the helper's pipes
  // close and its own bounds end it: the login callback wait is 180 s and the
  // callback read 3 s.
  // Inherit the desktop DBus session (Linux Secret Service) or the user's
  // security session (macOS Keychain) and external login.
  // No credentials or request contents enter argv or environment.
  base::Process process = base::LaunchProcess(cmd, options);
  child_input.reset();
  child_output.reset();
  if (!process.IsValid())
    return Failure("account_helper_unavailable");
  fcntl(parent_input.get(), F_SETFL, O_NONBLOCK);
  fcntl(parent_output.get(), F_SETFL, O_NONBLOCK);
  const auto deadline = base::TimeTicks::Now() + base::Seconds(240);
  size_t sent = 0;
  std::string output;
  bool eof = false;
  while (!eof && base::TimeTicks::Now() < deadline) {
    pollfd fds[2] = {{parent_output.get(), POLLIN, 0},
                     {parent_input.get(), POLLOUT, 0}};
    if (poll(fds, 2, 100) < 0)
      break;
    if (parent_input.is_valid() && (fds[1].revents & POLLOUT)) {
      const auto remaining = std::string_view(input).substr(sent);
      ssize_t n =
          write(parent_input.get(), remaining.data(), remaining.size());
      if (n > 0)
        sent += n;
      if (sent == input.size())
        parent_input.reset();
    }
    if (fds[0].revents & (POLLIN | POLLHUP)) {
      char buffer[4096];
      ssize_t n = read(parent_output.get(), buffer, sizeof(buffer));
      if (n == 0)
        eof = true;
      else if (n > 0)
        output.append(buffer, n);
      if (output.size() > 1048576)
        break;
    }
    if (fds[1].revents & (POLLERR | POLLHUP))
      parent_input.reset();
  }
  if (!eof || output.size() > 1048576) {
    process.Terminate(1, false);
    return Failure("account_helper_timeout_or_invalid_reply");
  }
  int exit_code = -1;
  if (!process.WaitForExitWithTimeout(base::Seconds(2), &exit_code)) {
    process.Terminate(1, false);
    return Failure("account_helper_timeout");
  }
  auto reply = base::JSONReader::ReadDict(output, base::JSON_PARSE_RFC);
  if (!reply || reply->FindInt("protocol").value_or(0) != 1 ||
      !reply->FindBool("ok").has_value() || (exit_code != 0 && exit_code != 1))
    return Failure("account_helper_invalid_reply");
  return std::move(*reply);
}
std::vector<AccountActionObserver *> &Observers() {
  static base::NoDestructor<std::vector<AccountActionObserver *>> observers;
  return *observers;
}
// Copies the list: an observer may remove itself while being notified.
void NotifyStarted(Profile *profile, const std::string &action) {
  const std::vector<AccountActionObserver *> observers = Observers();
  for (AccountActionObserver *observer : observers)
    if (std::ranges::find(Observers(), observer) != Observers().end())
      observer->OnAccountActionStarted(profile, action);
}
// Holds only a weak profile reference: the helper reply can outlive it.
void Finish(base::WeakPtr<Profile> profile, std::string action,
            base::OnceCallback<void(base::DictValue)> callback,
            base::DictValue reply) {
  if (Profile *alive = profile.get()) {
    const std::vector<AccountActionObserver *> observers = Observers();
    for (AccountActionObserver *observer : observers)
      if (std::ranges::find(Observers(), observer) != Observers().end())
        observer->OnAccountActionFinished(alive, action);
  }
  std::move(callback).Run(std::move(reply));
}
} // namespace
void AddAccountActionObserver(AccountActionObserver *observer) {
  if (observer && std::ranges::find(Observers(), observer) == Observers().end())
    Observers().push_back(observer);
}
void RemoveAccountActionObserver(AccountActionObserver *observer) {
  std::erase(Observers(), observer);
}
void RequestAccountAction(Profile *profile, base::DictValue request,
                          base::OnceCallback<void(base::DictValue)> callback,
                          AccountActionOrigin origin) {
  if (!profile || profile->IsOffTheRecord()) {
    std::move(callback).Run(Failure("private_profile_excluded"));
    return;
  }
  if (origin == AccountActionOrigin::kUser) {
    const std::string *found = request.FindString("action");
    std::string action = found ? *found : std::string();
    // Before the helper can act: observers order their state first.
    NotifyStarted(profile, action);
    callback = base::BindOnce(&Finish, profile->GetWeakPtr(),
                              std::move(action), std::move(callback));
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      // Pipe IO may block; the bounded helper exit wait also uses a base sync
      // primitive. Keep both allowances on this worker task, never the UI thread.
      {base::MayBlock(), base::WithBaseSyncPrimitives(),
       base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&Invoke, profile->GetPath(), std::move(request)),
      std::move(callback));
}
} // namespace surf
