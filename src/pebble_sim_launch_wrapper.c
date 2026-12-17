#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
  if (argc < 2)
    return 1;

  // Ask the Linux kernel to send SIGKILL to this process when its parent (Godot) dies
  prctl(PR_SET_PDEATHSIG, SIGKILL);

  // Edge case: Check if Godot already died in the microsecond before prctl() ran
  if (getppid() == 1) {
    return 1;
  }

  // Replace this wrapper process image directly with the target executable.
  // The kernel preserves the PR_SET_PDEATHSIG setting across execv().
  execv(argv[1], &argv[1]);
  return 1;
}
