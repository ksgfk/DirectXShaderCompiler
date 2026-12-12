set(LLVM_LINK_COMPONENTS Support MSSupport)

add_tablegen(radray-tblgen RADRAY
  RadRayTableGen.cpp
  SchemaValidator.cpp
  MetadataEmitter.cpp
  )
