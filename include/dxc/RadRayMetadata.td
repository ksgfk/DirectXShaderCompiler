// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// RadRay metadata schema 12. Table IDs and field order define the wire ABI.
// References contain module-local indices before encoding. The SDK sees
// indices into the corresponding table of the entire target lane.

class Kind<int id, string target = ""> {
  int Id = id;
  string Target = target;
}

def U32          : Kind<0>;
def F32          : Kind<1>;
def String       : Kind<2>;
def Words        : Kind<3>;
def Bytes        : Kind<4>;
def ModuleRef    : Kind<5,  "Module">;
def EntryRef     : Kind<6,  "Entry">;
def TypeRef      : Kind<7,  "Type">;
def BindingRef   : Kind<8,  "Binding">;
def PushRef      : Kind<9,  "Push">;
def SpecRef      : Kind<10, "Spec">;
def SamplerRef   : Kind<11, "Sampler">;
def RootRef      : Kind<12, "Root">;
def ParameterRef : Kind<13, "Parameter">;

class Init<int value> { int Value = value; }
def Zero          : Init<0>;
def Unknown       : Init<0xffffffff>;
def NotApplicable : Init<0xfffffffe>;

class Field<Kind kind, string name, Init initial = Zero> {
  Kind Type = kind;
  string Name = name;
  Init Initial = initial;
}

class Table<int id, string plural, list<Field> fields> {
  int Id = id;
  string Plural = plural;
  list<Field> Fields = fields;
}

def Module : Table<0, "Modules", [
  Field<String, "Profile">,
  Field<U32, "BytecodeOffset">,
  Field<U32, "BytecodeSize">,
  Field<U32, "ShaderModel", NotApplicable>,
  Field<U32, "Version">,
  Field<U32, "Generator", NotApplicable>,
  Field<U32, "AddressingModel", NotApplicable>,
  Field<U32, "MemoryModel", NotApplicable>,
  Field<U32, "FeaturesLow">,
  Field<U32, "FeaturesHigh">,
  Field<U32, "Environment", NotApplicable>,
  Field<U32, "Flags">,
  Field<U32, "HlslVersion", Unknown>,
  Field<U32, "SourceLanguage", Unknown>,
  Field<U32, "SourceVersion", Unknown>,
  Field<U32, "ValidatorVersion", NotApplicable>,
  Field<U32, "HashFlags", NotApplicable>,
  Field<Bytes, "ShaderHash">
]>;

def Entry : Table<1, "Entries", [
  Field<String, "Name">,
  Field<U32, "Stage">,
  Field<String, "UnmangledName">,
  Field<U32, "FunctionId", Unknown>,
  Field<U32, "ExecutionModel", NotApplicable>,
  Field<U32, "ThreadsX", NotApplicable>,
  Field<U32, "ThreadsY", NotApplicable>,
  Field<U32, "ThreadsZ", NotApplicable>,
  Field<U32, "WaveMin", Unknown>,
  Field<U32, "WaveMax", Unknown>,
  Field<U32, "WavePreferred", Unknown>,
  Field<U32, "GroupSharedBytes", Unknown>,
  Field<U32, "Flags">,
  Field<U32, "FeaturesLow">,
  Field<U32, "FeaturesHigh">,
  Field<U32, "MinShaderTarget", Unknown>,
  Field<U32, "AllowedStages", Unknown>,
  Field<U32, "PayloadBytes", Unknown>,
  Field<U32, "AttributeBytes", Unknown>,
  Field<RootRef, "RootIndex", Unknown>,
  Field<ModuleRef, "ModuleIndex">
]>;

def Binding : Table<2, "Bindings", [
  Field<String, "Name">,
  Field<U32, "Group", Unknown>,
  Field<U32, "Binding", Unknown>,
  Field<U32, "RegisterClass", Unknown>,
  Field<U32, "Type">,
  Field<U32, "Count", Init<1>>,
  Field<U32, "StageMask">,
  Field<U32, "Flags">,
  Field<U32, "Placement">,
  Field<SamplerRef, "SamplerIndex", Unknown>,
  Field<TypeRef, "TypeIndex", Unknown>,
  Field<U32, "HasDeclarationRegister">,
  Field<U32, "DeclarationRegisterSpace", Unknown>,
  Field<U32, "DeclarationRegisterNumber", Unknown>,
  Field<U32, "BufferByteSize", Unknown>,
  Field<U32, "InputAttachmentIndex", NotApplicable>,
  Field<U32, "InputScalarKind">,
  Field<U32, "MultisampledInput", NotApplicable>,
  Field<U32, "RegisterOrigin">,
  Field<U32, "BindingOrigin">,
  Field<U32, "DescriptorSet", Unknown>,
  Field<U32, "DescriptorBinding", Unknown>,
  Field<U32, "NativeId", Unknown>,
  Field<U32, "NativeType", Unknown>,
  Field<U32, "StorageClass", NotApplicable>,
  Field<String, "UserType">,
  Field<U32, "UserTypeOrigin">,
  Field<String, "Semantic">,
  Field<Words, "Dimensions">,
  Field<U32, "Dimension", NotApplicable>,
  Field<U32, "Arrayed", NotApplicable>,
  Field<U32, "Multisampled", NotApplicable>,
  Field<U32, "SampleCount", NotApplicable>,
  Field<U32, "Depth", NotApplicable>,
  Field<U32, "ImageFormat", NotApplicable>,
  Field<U32, "Sampled", NotApplicable>,
  Field<U32, "ScalarKind">,
  Field<U32, "NativeComponentType", NotApplicable>,
  Field<U32, "BitWidth", Unknown>,
  Field<U32, "Components", Unknown>,
  Field<U32, "ElementStride", NotApplicable>,
  Field<U32, "Comparison", NotApplicable>,
  Field<U32, "Access">,
  Field<U32, "KnownAccess">,
  Field<U32, "Counter", Unknown>,
  Field<BindingRef, "CounterIndex", Unknown>,
  Field<BindingRef, "OwnerIndex", Unknown>,
  Field<U32, "FeedbackType", NotApplicable>,
  Field<ModuleRef, "ModuleIndex">
]>;

def Type : Table<3, "Types", [
  Field<String, "Name">,
  Field<TypeRef, "ParentIndex", Unknown>,
  Field<U32, "Kind">,
  Field<U32, "ElementCount", Init<1>>,
  Field<U32, "Offset">,
  Field<U32, "Size">,
  Field<U32, "Stride">,
  Field<U32, "Flags">,
  Field<TypeRef, "TypeIndex", Unknown>,
  Field<String, "UnderlyingType">,
  Field<U32, "ScalarKind">,
  Field<U32, "NativeComponentType", NotApplicable>,
  Field<U32, "RowCount", Init<1>>,
  Field<U32, "ColumnCount", Init<1>>,
  Field<U32, "ElementKind">,
  Field<U32, "ElementSize">,
  Field<U32, "MatrixStride">,
  Field<U32, "BitWidth", Unknown>,
  Field<U32, "Alignment", Unknown>,
  Field<U32, "AllocationSize", Unknown>,
  Field<U32, "BitOffset", NotApplicable>,
  Field<U32, "BitCount", NotApplicable>,
  Field<U32, "SourceScalarKind">,
  Field<U32, "SourceBitCount", NotApplicable>,
  Field<U32, "PayloadAccess", NotApplicable>,
  Field<U32, "PayloadAccessOrigin">,
  Field<U32, "CBufferUsed", Unknown>,
  Field<U32, "Precise", Unknown>,
  Field<U32, "Access">,
  Field<U32, "StorageClass", NotApplicable>,
  Field<U32, "NativeOpcode", NotApplicable>,
  Field<Words, "NativeOperands">,
  Field<Words, "Dimensions">,
  Field<U32, "NativeId", Unknown>,
  Field<U32, "Member", Unknown>,
  Field<ModuleRef, "ModuleIndex">
]>;

def Push : Table<4, "RootConstants", [
  Field<String, "Name">,
  Field<U32, "RegisterSpace", Unknown>,
  Field<U32, "Register", Unknown>,
  Field<U32, "Offset">,
  Field<U32, "Size">,
  Field<U32, "StageMask">,
  Field<U32, "Flags">,
  Field<TypeRef, "TypeIndex", Unknown>,
  Field<U32, "NativeId", Unknown>,
  Field<ModuleRef, "ModuleIndex">
]>;

def Signature : Table<5, "Signatures", [
  Field<EntryRef, "EntryIndex">,
  Field<U32, "Direction">,
  Field<String, "Name">,
  Field<String, "Semantic">,
  Field<U32, "SemanticIndex", Unknown>,
  Field<U32, "SemanticOrigin">,
  Field<U32, "Location", Unknown>,
  Field<U32, "Component", Unknown>,
  Field<U32, "Index", Unknown>,
  Field<U32, "BuiltIn", NotApplicable>,
  Field<U32, "ScalarKind">,
  Field<U32, "NativeComponentType", NotApplicable>,
  Field<U32, "BitWidth", Unknown>,
  Field<U32, "ComponentCount", Unknown>,
  Field<U32, "Mask", Unknown>,
  Field<U32, "UsageMask", Unknown>,
  Field<U32, "Interpolation", Unknown>,
  Field<U32, "ParameterOrdinal", NotApplicable>,
  Field<U32, "ParameterQualifier", NotApplicable>,
  Field<U32, "Stream", Unknown>,
  Field<U32, "Flags">,
  Field<U32, "NativeId", Unknown>,
  Field<U32, "StorageClass", NotApplicable>,
  Field<U32, "Member", Unknown>,
  Field<TypeRef, "TypeIndex", Unknown>,
  Field<Words, "Dimensions">,
  Field<ModuleRef, "ModuleIndex">
]>;

def Use : Table<6, "Uses", [
  Field<EntryRef, "EntryIndex">,
  Field<BindingRef, "BindingIndex", Unknown>,
  Field<PushRef, "PushIndex", Unknown>,
  Field<SpecRef, "SpecIndex", Unknown>,
  Field<ParameterRef, "ParameterIndex", Unknown>,
  Field<SamplerRef, "SamplerIndex", Unknown>,
  Field<ModuleRef, "ModuleIndex">
]>;

def Alias : Table<7, "Aliases", [
  Field<BindingRef, "BindingIndex">,
  Field<String, "Name">,
  Field<U32, "Type">,
  Field<U32, "RegisterClass", Unknown>,
  Field<U32, "RegisterSpace", Unknown>,
  Field<U32, "Register", Unknown>,
  Field<ModuleRef, "ModuleIndex">
]>;

def Spec : Table<8, "Specializations", [
  Field<String, "Name">,
  Field<U32, "NativeId">,
  Field<U32, "SpecId", Unknown>,
  Field<U32, "TypeId">,
  Field<U32, "ScalarKind">,
  Field<U32, "BitWidth", Unknown>,
  Field<U32, "Opcode">,
  Field<Words, "Operands">,
  Field<Words, "Dependencies">,
  Field<Words, "DefaultWords">,
  Field<ModuleRef, "ModuleIndex">
]>;

def Mode : Table<9, "Modes", [
  Field<EntryRef, "EntryIndex">,
  Field<U32, "Mode">,
  Field<U32, "IdOperands">,
  Field<Words, "Operands">,
  Field<ModuleRef, "ModuleIndex">
]>;

def Requirement : Table<10, "Requirements", [
  Field<U32, "Capability", NotApplicable>,
  Field<String, "Extension">,
  Field<ModuleRef, "ModuleIndex">
]>;

def Decoration : Table<11, "Decorations", [
  Field<U32, "NativeId">,
  Field<U32, "Member", NotApplicable>,
  Field<U32, "Opcode">,
  Field<U32, "Decoration">,
  Field<Words, "Operands">,
  Field<String, "Text">,
  Field<ModuleRef, "ModuleIndex">
]>;

def Property : Table<12, "Properties", [
  Field<EntryRef, "EntryIndex", Unknown>,
  Field<String, "Name">,
  Field<Words, "Values">,
  Field<String, "Text">,
  Field<U32, "NativeId", Unknown>,
  Field<TypeRef, "TypeIndex", Unknown>,
  Field<U32, "Origin", Init<3>>,
  Field<ModuleRef, "ModuleIndex">
]>;

def Root : Table<13, "Roots", [
  Field<String, "Name">,
  Field<U32, "Version">,
  Field<U32, "Flags">,
  Field<U32, "Local">,
  Field<Bytes, "Serialized">,
  Field<ModuleRef, "ModuleIndex">
]>;

def Parameter : Table<14, "Parameters", [
  Field<U32, "Kind">,
  Field<U32, "RegisterClass">,
  Field<U32, "RegisterSpace">,
  Field<U32, "BaseRegister">,
  Field<U32, "RegisterCount", Init<1>>,
  Field<U32, "StageMask">,
  Field<U32, "Num32BitValues">,
  Field<SamplerRef, "SamplerIndex", Unknown>,
  Field<U32, "Visibility">,
  Field<U32, "ParameterIndex", NotApplicable>,
  Field<U32, "RangeIndex", NotApplicable>,
  Field<U32, "RangeOffset", NotApplicable>,
  Field<U32, "Flags">,
  Field<RootRef, "RootIndex">,
  Field<ModuleRef, "ModuleIndex">
]>;

def Sampler : Table<15, "Samplers", [
  Field<U32, "MagFilter">,
  Field<U32, "MinFilter">,
  Field<U32, "MipmapMode">,
  Field<U32, "AddressModeU">,
  Field<U32, "AddressModeV">,
  Field<U32, "AddressModeW">,
  Field<F32, "MipLodBias">,
  Field<U32, "AnisotropyEnable">,
  Field<F32, "MaxAnisotropy">,
  Field<U32, "CompareEnable">,
  Field<U32, "CompareOp">,
  Field<F32, "MinLod">,
  Field<F32, "MaxLod">,
  Field<U32, "BorderColor">,
  Field<U32, "ReductionMode">,
  Field<U32, "Flags">,
  Field<U32, "D3DFilter">,
  Field<U32, "D3DBorderColor">,
  Field<U32, "D3DMaxAnisotropy">,
  Field<ModuleRef, "ModuleIndex">
]>;

def Subobject : Table<16, "Subobjects", [
  Field<String, "Name">,
  Field<U32, "Kind">,
  Field<Words, "Values">,
  Field<RootRef, "RootIndex", Unknown>,
  Field<ModuleRef, "ModuleIndex">
]>;

def Association : Table<17, "Associations", [
  Field<String, "From">,
  Field<String, "To">,
  Field<String, "Relation">,
  Field<ModuleRef, "ModuleIndex">
]>;

def NodeRecord : Table<18, "NodeRecords", [
  Field<EntryRef, "EntryIndex">,
  Field<U32, "Direction">,
  Field<U32, "Index">,
  Field<String, "NodeName">,
  Field<U32, "NodeIndex", Unknown>,
  Field<U32, "Flags">,
  Field<U32, "Size", Unknown>,
  Field<U32, "Alignment", Unknown>,
  Field<U32, "MaxRecords", Unknown>,
  Field<U32, "SharedWith", Unknown>,
  Field<U32, "ArraySize", Unknown>,
  Field<U32, "AllowSparse", Unknown>,
  Field<U32, "DispatchGridOffset", Unknown>,
  Field<U32, "DispatchGridType", Unknown>,
  Field<U32, "DispatchGridComponents", Unknown>,
  Field<U32, "NativeId", Unknown>,
  Field<TypeRef, "TypeIndex", Unknown>,
  Field<ModuleRef, "ModuleIndex">
]>;
