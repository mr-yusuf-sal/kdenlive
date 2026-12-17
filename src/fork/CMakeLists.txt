# SPDX-License-Identifier: BSD-2-Clause
# SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)

# Everything this fork adds lives in this directory; upstream files only call into it.
set(kdenlive_SRCS
  ${kdenlive_SRCS}
  fork/aiaudiotask.cpp
  fork/commandserver.cpp
  fork/forkaudio.cpp
  fork/forkconfig.cpp
  fork/projectreloader.cpp
  PARENT_SCOPE)
