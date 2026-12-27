# cmake -DFROM=<file> -DTO=<directory> -P CopyFile.cmake
# Keeps the time of the file, unlike cmake -E copy.
file(COPY "${FROM}" DESTINATION "${TO}")
