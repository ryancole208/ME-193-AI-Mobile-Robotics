// One thread at a time: loop() and the Bridge handlers (see the note in sketch.ino, 12-08).
#pragma once
#include <Arduino.h>

K_MUTEX_DEFINE(loopLock);
struct LoopLock {
  LoopLock()  { k_mutex_lock(&loopLock, K_FOREVER); }
  ~LoopLock() { k_mutex_unlock(&loopLock); }
};
template <auto Fn> struct Locked;   // (not "F": Arduino has an F() macro)
template <typename R, typename... A, R (*Fn)(A...)> struct Locked<Fn> {
  static R call(A... a) { LoopLock lock; return Fn(a...); }
};
