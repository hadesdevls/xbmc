/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <fcntl.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#ifndef HADES_RESCUE_TEST_NO_FILTER // (the sanitizers of a test need more system calls)
#include <cerrno>
#include <initializer_list>

#include <seccomp.h>
#endif

/*!
 * \file
 * \brief Hades: what the program that answers while Kodi does not can still ask of the kernel, once it has read who may
 *        come in: it reads what strangers send, and this is what is left to somebody who takes it over
 *
 * systemd is built without seccomp in LibreELEC, so the unit cannot say it. What is not here ends the program at once.
 */
namespace HADESWEB::RESCUE
{

/*!
 * \brief From here to the end of the program: it answers its porter, reads files and asks at a local socket (Helper.h)
 * \param lock the file that it writes, which is open already; -1: none
 * \return false: it could not be done, and nobody is to be answered then
 */
inline bool Confine([[maybe_unused]] int lock)
{
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0)
    return false;
#ifndef HADES_RESCUE_TEST_NO_FILTER
  scmp_filter_ctx filter = seccomp_init(SCMP_ACT_KILL_PROCESS);
  bool good = filter != nullptr;
  const auto allow = [&](int call, std::initializer_list<scmp_arg_cmp> only = {})
  {
    good = good && seccomp_rule_add_array(filter, SCMP_ACT_ALLOW, call, static_cast<unsigned int>(only.size()), only.begin()) == 0;
  };
  const auto has = [](unsigned int argument, scmp_datum_t mask, scmp_datum_t value)
  { return scmp_arg_cmp{argument, SCMP_CMP_MASKED_EQ, mask, value}; };
  const auto is = [](unsigned int argument, scmp_datum_t value)
  { return scmp_arg_cmp{argument, SCMP_CMP_EQ, value, 0}; };

  for (const int call :
       {SCMP_SYS(read), SCMP_SYS(readv), SCMP_SYS(write), SCMP_SYS(writev), SCMP_SYS(close), SCMP_SYS(lseek),
        SCMP_SYS(fstat), SCMP_SYS(newfstatat), SCMP_SYS(getdents64), SCMP_SYS(poll), SCMP_SYS(ppoll),
        SCMP_SYS(accept4), SCMP_SYS(connect), SCMP_SYS(recvfrom), SCMP_SYS(sendto), SCMP_SYS(shutdown),
        SCMP_SYS(getsockopt), SCMP_SYS(eventfd2), SCMP_SYS(clock_gettime), SCMP_SYS(clock_nanosleep), SCMP_SYS(futex),
        SCMP_SYS(munmap), SCMP_SYS(mremap), SCMP_SYS(brk), SCMP_SYS(madvise), SCMP_SYS(getrandom), SCMP_SYS(getpid),
        SCMP_SYS(gettid), SCMP_SYS(sched_getaffinity), SCMP_SYS(sched_yield), SCMP_SYS(set_robust_list), SCMP_SYS(rseq),
        SCMP_SYS(rt_sigreturn), SCMP_SYS(rt_sigprocmask), SCMP_SYS(rt_sigaction), SCMP_SYS(restart_syscall),
        SCMP_SYS(exit), SCMP_SYS(exit_group)})
    allow(call);
  // files, but only to read what there is
  allow(SCMP_SYS(openat), {has(2, O_ACCMODE | O_CREAT | O_TRUNC | O_APPEND | (O_TMPFILE & ~O_DIRECTORY), O_RDONLY)});
  // the socket of the few words, which is of this system
  allow(SCMP_SYS(socket), {is(0, AF_UNIX), has(1, ~static_cast<scmp_datum_t>(SOCK_CLOEXEC) & 0xffffffff, SOCK_STREAM)});
  // memory, but none that a program could run from
  allow(SCMP_SYS(mmap), {has(2, PROT_EXEC, 0), has(3, MAP_ANONYMOUS, MAP_ANONYMOUS)});
  allow(SCMP_SYS(mprotect), {has(2, PROT_EXEC, 0)});
  // the flags of what is open already
  for (const scmp_datum_t flags : {F_GETFL, F_SETFL, F_GETFD, F_SETFD})
    allow(SCMP_SYS(fcntl), {is(1, flags)});
  // a thread of its own, never another process. (What clone3 is asked for cannot be looked at from here: with "there is
  // no such call" the C library asks with clone)
  allow(SCMP_SYS(clone), {has(0, CLONE_THREAD | CLONE_VM | CLONE_NEWNS | CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNET,
                              CLONE_THREAD | CLONE_VM)});
  good = good && seccomp_rule_add(filter, SCMP_ACT_ERRNO(ENOSYS), SCMP_SYS(clone3), 0) == 0;
  allow(SCMP_SYS(prctl), {is(0, PR_SET_NAME)});
  if (lock >= 0)
    for (const int call : {SCMP_SYS(pwrite64), SCMP_SYS(ftruncate), SCMP_SYS(fsync)})
      allow(call, {is(0, static_cast<scmp_datum_t>(lock))});
  good = good && seccomp_load(filter) == 0;
  if (filter)
    seccomp_release(filter);
  return good;
#else
  return true;
#endif
}

} // namespace HADESWEB::RESCUE
