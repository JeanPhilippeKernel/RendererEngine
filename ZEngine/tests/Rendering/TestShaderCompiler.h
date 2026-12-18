#pragma once
#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <gtest/gtest.h>
#include <vector>

namespace ZEngine::Tests
{
    struct GlslangLifetime
    {
        bool Ready = glslang::InitializeProcess();
        ~GlslangLifetime()
        {
            if (Ready)
            {
                glslang::FinalizeProcess();
            }
        }
    };

    inline bool CompileShaderStage(const char* text, int length, EShLanguage stage, std::vector<uint32_t>& words)
    {
        glslang::TShader shader(stage);
        shader.setStringsWithLengths(&text, &length, 1);
        shader.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 460);
        shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
        shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
        constexpr auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
        if (!shader.parse(GetDefaultResources(), 460, false, messages))
        {
            ADD_FAILURE() << shader.getInfoLog();
            return false;
        }
        glslang::TProgram program{};
        program.addShader(&shader);
        if (!program.link(messages))
        {
            ADD_FAILURE() << program.getInfoLog();
            return false;
        }
        glslang::GlslangToSpv(*program.getIntermediate(stage), words);
        return !words.empty();
    }
} // namespace ZEngine::Tests
