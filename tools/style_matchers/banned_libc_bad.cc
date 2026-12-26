// Known-bad input of banned_libc.query: a use of each family.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cstdlib>
#include <cstring>

int Parsed(const char *text) { return ::atoi(text); }           // HIT
long ParsedByStd(const char *text) { return std::atol(text); }  // HIT
double Real(const char *text) { return atof(text); }            // HIT
long Asked(const char *text, char *&end) {
  return ::strtol(text, &end, 10);  // HIT
}
unsigned long long Wide(const char *text) {
  return std::strtoull(text, nullptr, 0);  // HIT
}
int Scanned(const char *text, int *value) {
  return ::sscanf(text, "%d", value);  // HIT
}
void Joined(char *out, const char *text) {
  ::strcpy(out, text);      // HIT
  ::strncpy(out, text, 4);  // HIT
  std::strcat(out, text);   // HIT
}
char *Word(char *text) { return ::strtok(text, " "); }  // HIT
char *NextWord(char *text, char **rest) {
  return ::strtok_r(text, " ", rest);  // HIT
}
using Parser = int (*)(const char *);
Parser Taken() { return &::atoi; }  // HIT
