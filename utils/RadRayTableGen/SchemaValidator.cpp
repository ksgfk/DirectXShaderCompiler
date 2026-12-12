// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#include "RadRayTableGen.h"
#include "llvm/TableGen/Error.h"
#include "llvm/TableGen/Record.h"
#include <set>

using namespace llvm;

namespace radray_tblgen {
namespace {
// RecordKeeper enumerates named definitions by name, not in declaration order.
std::vector<Record *> inIdOrder(RecordKeeper &records, const char *base) {
  auto defs = records.getAllDerivedDefinitions(base);
  if (defs.empty())
    PrintFatalError(Twine("missing RadRay definitions for ") + base);
  std::vector<Record *> ordered(defs.size());
  for (Record *def : defs) {
    const int64_t id = def->getValueAsInt("Id");
    if (id < 0 || uint64_t(id) >= ordered.size())
      PrintFatalError(def->getLoc(),
                      Twine(base) + " IDs must be contiguous from zero");
    if (ordered[id])
      PrintFatalError(def->getLoc(), Twine("duplicate ") + base + " ID for " +
                                         ordered[id]->getName() + " and " +
                                         def->getName());
    ordered[id] = def;
  }
  return ordered;
}

void checkName(Record *record, StringRef name) {
  constexpr char letters[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
  if (name.empty() ||
      StringRef(letters).find(name.front()) == StringRef::npos ||
      name.find_first_not_of(
          "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
          StringRef::npos)
    PrintFatalError(record->getLoc(), "invalid C++ name '" + name + "'");
}
} // namespace

Schema readSchema(RecordKeeper &records) {
  Schema schema;
  auto tables = inIdOrder(records, "Table");
  if (tables.front()->getName() != "Module")
    PrintFatalError(tables.front()->getLoc(), "section zero must be Module");

  for (Record *def : inIdOrder(records, "Kind")) {
    Kind kind{def->getName(), def->getValueAsString("Target")};
    if (!kind.Target.empty()) {
      const auto *target = records.getDef(kind.Target);
      if (!target || !target->isSubClassOf("Table") ||
          kind.Name != kind.Target + "Ref")
        PrintFatalError(def->getLoc(),
                        "invalid reference target for " + kind.Name);
    } else if (!kind.isRange() && kind.Name != "U32" && kind.Name != "F32") {
      PrintFatalError(def->getLoc(), "unsupported storage kind " + kind.Name);
    }
    schema.Kinds.push_back(kind);
  }

  std::set<std::string> lists;
  for (Record *def : tables) {
    Table table{def->getName(), def->getValueAsString("Plural"), {}};
    checkName(def, table.Name);
    checkName(def, table.Plural);
    if (!lists.insert(table.Plural).second)
      PrintFatalError(def->getLoc(), "duplicate table name " + table.Plural);
    std::set<std::string> names;
    for (Record *member : def->getValueAsListOfDefs("Fields")) {
      const auto name = member->getValueAsString("Name");
      checkName(member, name);
      if (!names.insert(name).second || name == "Table" || name == "TableName")
        PrintFatalError(member->getLoc(),
                        "duplicate field " + table.Name + "." + name);
      const auto id =
          unsigned(member->getValueAsDef("Type")->getValueAsInt("Id"));
      const auto &kind = schema.Kinds[id];
      const auto value =
          member->getValueAsDef("Initial")->getValueAsInt("Value");
      if (value < 0 || value > UINT32_MAX ||
          ((kind.isRange() || kind.Name == "F32") && value != 0) ||
          (!kind.Target.empty() && value != 0 && value != UINT32_MAX))
        PrintFatalError(member->getLoc(),
                        "invalid default for " + table.Name + "." + name);
      if ((kind.Name == "ModuleRef" || name == "ModuleIndex") &&
          (table.Name == "Module" || kind.Name != "ModuleRef" ||
           name != "ModuleIndex" || value != 0))
        PrintFatalError(member->getLoc(),
                        "invalid ModuleIndex for " + table.Name);
      table.Fields.push_back({name, id, uint32_t(value)});
    }
    // Reader::sameModule reads the last word before following any references.
    if (table.Fields.empty() ||
        (table.Name != "Module" && table.Fields.back().Name != "ModuleIndex"))
      PrintFatalError(def->getLoc(), table.Name + " must end with ModuleIndex");
    schema.Tables.push_back(std::move(table));
  }
  return schema;
}
} // namespace radray_tblgen
