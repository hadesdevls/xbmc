set(SOURCES PosixDirectory.cpp
            PosixFile.cpp)

set(HEADERS DirEntry.h
            PosixDirectory.h
            PosixFile.h)

if(TARGET ${APP_NAME_LC}::SmbClient)
  list(APPEND SOURCES SMBContextPool.cpp
                      SMBDirectory.cpp
                      SMBFile.cpp
                      SMBWSDiscovery.cpp
                      SMBWSDiscoveryListener.cpp
                      SMBWSDiscoveryUtils.cpp
                      SMBZeroconfServers.cpp)
  list(APPEND HEADERS SMBContextPool.h
                      SMBDirectory.h
                      SMBFile.h
                      SMBWSDiscovery.h
                      SMBWSDiscoveryListener.h
                      SMBWSDiscoveryUtils.h
                      SMBZeroconfServers.h
                      UnansweredNames.h)
endif()

core_add_library(platform_posix_filesystem)
