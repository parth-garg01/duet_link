# Shared warning configuration.
#
# The build is kept warning clean on both toolchains. A new warning is treated
# as a defect report, because most of the classes of bug that hurt a streaming
# pipeline (narrowing conversions, unused results, sign mismatches) show up here
# first.

function(ipd_set_target_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE
      /W4
      /permissive-
      /w14242  # conversion loses data
      /w14254  # larger bit field assigned to smaller
      /w14263  # member function does not override
      /w14265  # class has virtual functions but no virtual destructor
      /w14287  # unsigned/negative constant mismatch
      /w14296  # expression is always true or false
      /w14311  # pointer truncation
      /w14545  # expression before comma has no effect
      /w14826  # sign extending conversion
      /w14905  # wide string literal cast
      /w14906  # string literal cast
      /w14928  # illegal copy initialization
    )
    if(IPD_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE /WX)
    endif()
    target_compile_definitions(${target} PRIVATE
      _CRT_SECURE_NO_WARNINGS
      NOMINMAX
      WIN32_LEAN_AND_MEAN
    )
  else()
    target_compile_options(${target} PRIVATE
      -Wall
      -Wextra
      -Wshadow
      -Wnon-virtual-dtor
      -Wcast-align
      -Wunused
      -Woverloaded-virtual
      -Wnull-dereference
      -Wdouble-promotion
      -Wformat=2
    )
    if(IPD_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
    if(WIN32)
      target_compile_definitions(${target} PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        _WIN32_WINNT=0x0A00  # Windows 10
      )
    endif()
  endif()
endfunction()
