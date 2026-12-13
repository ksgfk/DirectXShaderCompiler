// RUN: %dxc -T ps_6_0 -E main -Vd -spirv %s -Fo %t.spv -Fc %t.spvasm
// RUN: FileCheck %s --input-file=%t.spvasm

// Keep the string long enough to allocate storage. LeakSanitizer checks both
// the attribute on the template and its copy on the instantiated field.
// CHECK: OpDecorateString %out_var_SV_TARGET UserSemantic "long_attribute_on_templated_field"

template <typename T>
struct Output {
  [[vk::location(0), vk::ext_decorate_string(5635, "long_attribute_on_templated_field")]]
  T value : SV_TARGET;
};

Output<float4> main() {
  Output<float4> result;
  result.value = 1.0;
  return result;
}
