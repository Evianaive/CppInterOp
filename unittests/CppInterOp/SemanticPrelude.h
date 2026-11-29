#pragma once

struct ParentType {
  int Value = 7;
};

inline int parent_fn(ParentType Value) {
  return Value.Value;
}
