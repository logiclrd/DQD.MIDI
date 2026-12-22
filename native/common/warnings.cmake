# Apply to every native target in the including directory, including test
# fixtures. Keep the warning policy consistent on Windows, Linux and macOS.
if(MSVC)
  add_compile_options(/W4 /WX)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Werror)
else()
  message(FATAL_ERROR "Define a warnings-as-errors policy for compiler ${CMAKE_CXX_COMPILER_ID}")
endif()
