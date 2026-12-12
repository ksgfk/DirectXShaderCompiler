// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace llvm {
class RecordKeeper;
class raw_ostream;
} // namespace llvm

namespace radray_tblgen {
struct Kind {
  std::string Name;
  std::string Target;

  bool isRange() const {
    return Name == "String" || Name == "Words" || Name == "Bytes";
  }
  unsigned width() const { return isRange() ? 8 : 4; }
};

struct Field {
  std::string Name;
  unsigned KindIndex;
  uint32_t Initial;
};

struct Table {
  std::string Name;
  std::string Plural;
  std::vector<Field> Fields;
};

// Kinds and tables are indexed by their explicit IDs. Field order is the
// order of the list on the table, which is also the wire order.
struct Schema {
  std::vector<Kind> Kinds;
  std::vector<Table> Tables;
};

Schema readSchema(llvm::RecordKeeper &records);
void emitRecords(const Schema &schema, llvm::raw_ostream &out);
void emitVisitors(const Schema &schema, llvm::raw_ostream &out);
void emitInternal(const Schema &schema, llvm::raw_ostream &out);
void emitDocumentation(const Schema &schema, llvm::raw_ostream &out);
} // namespace radray_tblgen
