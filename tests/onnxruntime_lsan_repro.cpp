#include <onnxruntime_cxx_api.h>

#include <array>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    std::cout << "ONNX Runtime version: " << OrtGetApiBase()->GetVersionString() << '\n';
    try {
        if (argc == 2 && std::string(argv[1]) == "--default-env") {
            // Isolate the default C++ Env overload when investigating vendor
            // process-lifetime allocations. No ARISE code or model is used.
            Ort::Env environment;
            return 0;
        }
        Ort::Env environment(ORT_LOGGING_LEVEL_WARNING, "arise_onnxruntime_lsan_repro");
        if (argc == 1) return 0;

        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(4);
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        Ort::Session session(environment, argv[1], options);
        if (argc == 2) return 0;

        std::vector<int64_t> input_ids{101, 2023, 3185, 2003, 6919, 1998, 18988, 102};
        std::vector<int64_t> attention_mask(input_ids.size(), 1);
        const std::array<int64_t, 2> shape{1, static_cast<int64_t>(input_ids.size())};
        const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        std::array<Ort::Value, 2> inputs{
            Ort::Value::CreateTensor<int64_t>(memory, input_ids.data(), input_ids.size(), shape.data(), shape.size()),
            Ort::Value::CreateTensor<int64_t>(memory, attention_mask.data(), attention_mask.size(), shape.data(), shape.size())};
        const std::array<const char*, 2> input_names{"input_ids", "attention_mask"};
        const std::array<const char*, 1> output_names{"logits"};
        const auto outputs = session.Run(Ort::RunOptions{nullptr}, input_names.data(), inputs.data(), inputs.size(),
                                         output_names.data(), output_names.size());
        if (outputs.size() != 1) return 2;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 3;
    }
}
