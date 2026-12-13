//===--- AttrImpl.cpp - Classes for representing attributes -----*- C++ -*-===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
//  This file contains out-of-line methods for Attr classes.
//
//===----------------------------------------------------------------------===//

#include "clang/AST/Attr.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Expr.h"
#include "clang/AST/Type.h"
#include "llvm/ADT/StringSwitch.h"
#include <memory>
using namespace clang;

void Attr::registerStringArgCleanup(ASTContext &Ctx, std::string *Args,
                                    unsigned Count) {
  auto Destroy = [](void *Arg) {
    std::destroy_at(static_cast<std::string *>(Arg));
  };
  for (unsigned I = 0; I != Count; ++I)
    Ctx.AddDeallocation(Destroy, Args + I);
}

#include "clang/AST/AttrImpl.inc"
