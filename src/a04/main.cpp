#include <cstddef>
#include <cstdint>
#include <iostream>
#include <volk.h>
#include <vulkan/vulkan_core.h>

#define GLM_FORCE_RADIANS
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>
#include <glm/gtc/matrix_access.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <imgui.h>

#include "core/check_error.hpp"
#include "core/filesystem.hpp"
#include "core/vulkan_app.hpp"

#include "common/buffer.hpp"
#include "common/image.hpp"
#include "common/scene.hpp"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

//--------------------------------------------------------------------------------------------------

constexpr uint32_t WIDTH = 1920;
constexpr uint32_t HEIGHT = 1080;
constexpr bool VSYNC = false;

const std::string SCENE = "assets/hidden_alley.glb";

//--------------------------------------------------------------------------------------------------

struct Material {
    glm::vec4 baseColor;
    float metallic;
    float roughness;

    int32_t textureAlbedo;
    int32_t textureMetalRough;
    int32_t textureNormal;
    VkBool32 hasBakedAo;

    uint32_t alphaMode;
    float alphaCutoff;
};

struct ForwardPushConstants {
    glm::mat4 model;
    glm::mat3 normal;
    uint32_t materialIdx;
};

struct ForwardUniformBuffer {
    glm::mat4 viewProj;

    glm::vec4 camPos;
    glm::vec4 sunDir;
    glm::vec3 sunCol;
    float sunIntensity;
    glm::vec3 ambientColor;
    float ambientIntensity;
};

struct ComposePushConstants {
    glm::mat4 viewProjInv;
};

struct RtxPushConstants {
    glm::mat4 viewProjInv;
};

struct RtxMesh {
    VkDeviceAddress materialBufferAddress;
    VkDeviceAddress vertexBufferAddress;
    VkDeviceAddress indexBufferAddress;
};

//--------------------------------------------------------------------------------------------------

class Assignment final {
  public:
    void init() {
        if (!m_scene.load(SCENE)) {
            fprintf(stderr, "Loading of scene failed!");
            exit(1);
        }

        m_sunDir = glm::normalize(glm::vec3(0.3683f, -0.9278f, 0.0586f));
        m_sunCol = glm::vec3(0.950f, 0.906f, 0.867f);
        m_sunIntensity = 8.f;
        m_ambientIntensity = 0.2f;

        m_app.setCameraFirstPerson(glm::vec3(0.0f, 1.2f, 4.0f), glm::vec3(0.f, 0.f, -1.f));
        m_app.setSceneSize(m_scene.sizeWorld / 5.f);
        m_app.setCameraFov(46);

        m_app.enableRTX();
        VK_CHECK(m_app.init("Crat3r", WIDTH, HEIGHT, VSYNC));

        addDebugPlane();

        createForwardFrameDescriptorSetLayout();
        createForwardMaterialDescriptorSetLayout();
        createForwardPipelineLayout();
        createForwardPipelines();

        createComposeDescriptorSetLayout();
        createComposePipelineLayout();
        createComposePipeline();

        createColorResources();
        createDepthResources();

        createVertexBuffers();
        createIndexBuffers();

        createTextures();
        createTextureSampler();

        createMaterialBuffer();
        createFrameUniformBuffers();

        createEnvironmentImage();

        // ==================================================

        queryRaytraceProperties();

        createBottomLevelAS();
        createTopLevelAS();

        createRaytraceDescriptorSetLayout();
        createRaytracePipelineLayout();
        createRaytracePipeline();
        createRaytraceShaderBindingTable();
        createRaytraceTargetImage();
        createRaytraceMeshBuffer();

        // ==================================================

        createDescriptorPool();
        createFrameDescriptorSets();
        createMaterialDescriptorSet();
        createComposeDescriptorSet();
        createRaytraceDescriptorSets();
    }

    void run() {
        m_app.run(
            [&]() { // onRenderUi
                buildUi();
            },
            [&](VkCommandBuffer commandBuffer) { // onRender
                m_scene.updateAnimationState(m_app.getDeltaTime());
                recordCommandBuffer(commandBuffer);
                recordCommandBufferTrace(commandBuffer);
                recordCommandBufferCompose(commandBuffer);
            },
            [&]() { // onResize
                freeColorResources();
                freeDepthResources();
                freeRaytraceTargetImage();

                createColorResources();
                createDepthResources();
                createRaytraceTargetImage();

                updateComposeDescriptorSet();
                updateRaytraceDescriptorSet();
            }
        );
    }

    void deinit() {
        const VkDevice device = m_app.getDevice();
        const VmaAllocator allocator = m_app.getAllocator();

        freeRaytraceTargetImage();

        // TODO: Assignment 4.x
        // Destroy and free any ressources you have created.

        // 4.1
        for(auto& as : blasHandles)
            vkDestroyAccelerationStructureKHR(device, as, nullptr);
        for(auto& buf : blasBuffers)
            buf.deinit(allocator);
        vkDestroyAccelerationStructureKHR(device, tlasHandle, nullptr);
        tlasBuffer.deinit(allocator);

        // 4.3
        vkDestroyDescriptorSetLayout(device, m_raytraceDescriptorSetLayout, nullptr);
        vkDestroyPipelineLayout(device, m_raytracePipelineLayout, nullptr);
        vkDestroyPipeline(device, m_raytracePipeline, nullptr);
        rayTracingBuffer.deinit(allocator);

        // 4.5
        vkDestroyDescriptorSetLayout(device, m_raytraceClosestHitDescriptorSetLayout, nullptr);
        m_rtxMeshBuffer.deinit(allocator);

        vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);

        vkDestroyImageView(device, m_environmentImageView, nullptr);
        m_environmentImage.deinit(allocator);

        vkDestroySampler(device, m_textureSampler, nullptr);
        for (const auto& imageView : m_textureImageViews)
            vkDestroyImageView(device, imageView, nullptr);
        for (auto& image : m_textureImages)
            image.deinit(allocator);

        for (auto& buf : m_vertexBuffers)
            buf.deinit(allocator);
        for (auto& buf : m_indexBuffers)
            buf.deinit(allocator);

        m_materialsBuffer.deinit(allocator);

        for (auto& buf : m_frameUniformBuffers) {
            vmaUnmapMemory(allocator, buf.allocation);
            buf.deinit(allocator);
        }

        freeDepthResources();
        freeColorResources();

        vkDestroyPipeline(device, m_composePipeline, nullptr);
        vkDestroyPipelineLayout(device, m_composePipelineLayout, nullptr);
        vkDestroyDescriptorSetLayout(device, m_composeDescriptorSetLayout, nullptr);

        vkDestroyPipeline(device, m_prepassPipelineOpaque, nullptr);
        vkDestroyPipeline(device, m_prepassPipelineMask, nullptr);
        vkDestroyPipeline(device, m_forwardPipelineOpaque, nullptr);
        vkDestroyPipeline(device, m_forwardPipelineBlend, nullptr);
        vkDestroyPipelineLayout(device, m_forwardPipelineLayout, nullptr);
        vkDestroyDescriptorSetLayout(device, m_forwardFrameDescriptorSetLayout, nullptr);
        vkDestroyDescriptorSetLayout(device, m_forwardMaterialDescriptorSetLayout, nullptr);

        m_app.deinit();
    }

  private:
    VulkanApp m_app;
    Scene m_scene;

    VkDescriptorSetLayout m_forwardMaterialDescriptorSetLayout;
    VkDescriptorSetLayout m_forwardFrameDescriptorSetLayout;
    VkPipelineLayout m_forwardPipelineLayout;
    VkPipeline m_prepassPipelineOpaque;
    VkPipeline m_prepassPipelineMask;
    VkPipeline m_forwardPipelineOpaque;
    VkPipeline m_forwardPipelineBlend;

    VkDescriptorSetLayout m_composeDescriptorSetLayout;
    VkPipelineLayout m_composePipelineLayout;
    VkPipeline m_composePipeline;

    Image m_colorImage;
    VkImageView m_colorImageView;
    Image m_normalImage;
    VkImageView m_normalImageView;
    Image m_depthImage;
    VkImageView m_depthImageView;

    std::vector<Buffer> m_vertexBuffers;
    std::vector<Buffer> m_indexBuffers;

    std::vector<Image> m_textureImages;
    std::vector<VkImageView> m_textureImageViews;
    VkSampler m_textureSampler;

    Buffer m_materialsBuffer;

    std::vector<Buffer> m_frameUniformBuffers;
    std::vector<void*> m_frameUniformBuffersMapped;

    Image m_environmentImage;
    VkImageView m_environmentImageView;

    VkDescriptorPool m_descriptorPool;
    VkDescriptorSet m_materialsDescriptorSet;
    std::vector<VkDescriptorSet> m_frameDescriptorSets;
    VkDescriptorSet m_composeDescriptorSet;

    // TODO: Assignment 4.x
    // Add any other necessary class members here.

    // 4.1
    VkPhysicalDeviceAccelerationStructurePropertiesKHR asProperties;
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR rtProperties;
    std::vector<Buffer> blasBuffers;
    std::vector<VkAccelerationStructureKHR> blasHandles;
    Buffer tlasBuffer;
    VkAccelerationStructureKHR tlasHandle;

    // 4.3
    VkDescriptorSetLayout m_raytraceDescriptorSetLayout;
    VkPipelineLayout m_raytracePipelineLayout;
    VkPipeline m_raytracePipeline;
    size_t m_rayTracingGroupCount;
    std::vector<VkDescriptorSet> m_raytraceDescriptorSets;
    Buffer rayTracingBuffer;
    std::vector<VkStridedDeviceAddressRegionKHR> regions;

    // 4.5
    VkDescriptorSetLayout m_raytraceClosestHitDescriptorSetLayout;
    Buffer m_rtxMeshBuffer;

    Image m_raytraceTargetImage;
    VkImageView m_raytraceTargetImageView;

    struct DrawNode {
        glm::mat4 transform;
        uint32_t meshIdx;
    };
    std::vector<DrawNode> m_drawListOpaque;
    std::vector<DrawNode> m_drawListMask;
    std::vector<DrawNode> m_drawListBlend;

    bool m_enableDebugPlane = false;
    uint32_t m_debugPlaneNodeIdx = 0;

    glm::vec3 m_sunPos{};
    glm::vec3 m_sunDir{};
    glm::vec3 m_sunCol{};
    float m_sunIntensity = 10.f;
    float m_ambientIntensity = 0.1f;
    glm::vec3 m_ambientColor = {0.55f, 0.75f, 0.90f};

  private:
    static constexpr VkFormat FORMAT_COLOR = VK_FORMAT_R16G16B16A16_SFLOAT;
    static constexpr VkFormat FORMAT_NORMAL = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    static constexpr VkFormat FORMAT_DEPTH = VK_FORMAT_D32_SFLOAT;

  private:
    //--------------------------------------------------------------------------------------------------

    void addDebugPlane() {
        const uint32_t meshIdx = m_scene.meshes.size();
        const uint32_t materialIdx = m_scene.materials.size();
        const uint32_t nodeIdx = m_scene.nodes.size();

        m_scene.meshes.push_back(
            Scene::Mesh{
                .name = "debug_plane_mesh",
                .vertices =
                    {
                        {{-5.f, -0.1f, -15.f}, {0.f, 0.f}, {0.f, 1.f, 0.f}, {1.f, 0.f, 0.f}},
                        {{5.f, -0.1f, -15.f}, {1.f, 0.f}, {0.f, 1.f, 0.f}, {1.f, 0.f, 0.f}},
                        {{5.f, -0.1f, 5.f}, {1.f, 1.f}, {0.f, 1.f, 0.f}, {1.f, 0.f, 0.f}},
                        {{-5.f, -0.1f, 5.f}, {0.f, 1.f}, {0.f, 1.f, 0.f}, {1.f, 0.f, 0.f}},
                    },
                .indices = {0, 2, 1, 0, 3, 2},
                .materialIdx = materialIdx,
                .aabbMin = {-5.f, 0.f, -5.f},
                .aabbMax = {5.f, 0.f, 5.f},
            }
        );

        m_scene.materials.push_back(
            Scene::Material{
                .name = "debug_plane_mat",
                .colDiffuse = {0.f, 0.f, 0.f},
                .opacity = 1.f,
                .metallic = 1.f,
                .roughness = 0.f,
                .alphaMode = Scene::Material::AlphaMode::Opaque,
            }
        );

        m_scene.nodes.push_back(
            Scene::Node{
                .name = "debug_plane_node",
                .transform = glm::mat4(1.f),
                .meshes{meshIdx},
                .children = {},
            }
        );

        m_debugPlaneNodeIdx = nodeIdx;
    }

    void createForwardFrameDescriptorSetLayout() {
        // TODO: Assignment 4.2
        // Add a binding for a descriptor of type acceleration structure.

        const std::array layoutBindings = {
            VkDescriptorSetLayoutBinding{
                .binding = 0,
                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
            },
            VkDescriptorSetLayoutBinding{
                .binding = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
            },
            VkDescriptorSetLayoutBinding{
                .binding = 2,
                .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT
            }
        };

        const VkDescriptorSetLayoutCreateInfo layoutInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = layoutBindings.size(),
            .pBindings = layoutBindings.data(),
        };

        VK_CHECK(
            vkCreateDescriptorSetLayout(m_app.getDevice(), &layoutInfo, nullptr, &m_forwardFrameDescriptorSetLayout)
        );
    }

    void createForwardMaterialDescriptorSetLayout() {
        const std::array layoutBindings = {
            VkDescriptorSetLayoutBinding{
                .binding = 0,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
            },
            VkDescriptorSetLayoutBinding{
                .binding = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = static_cast<uint32_t>(m_scene.textures.size()),
                .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
            },
        };

        const VkDescriptorSetLayoutCreateInfo layoutInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = layoutBindings.size(),
            .pBindings = layoutBindings.data(),
        };

        VK_CHECK(
            vkCreateDescriptorSetLayout(m_app.getDevice(), &layoutInfo, nullptr, &m_forwardMaterialDescriptorSetLayout)
        );
    }

    void createForwardPipelineLayout() {
        const VkPushConstantRange pushConstant{
            .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            .offset = 0,
            .size = sizeof(ForwardPushConstants),
        };

        const std::array setLayouts{m_forwardFrameDescriptorSetLayout, m_forwardMaterialDescriptorSetLayout};

        const VkPipelineLayoutCreateInfo pipelineLayoutInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = setLayouts.size(),
            .pSetLayouts = setLayouts.data(),
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &pushConstant,
        };

        VK_CHECK(vkCreatePipelineLayout(m_app.getDevice(), &pipelineLayoutInfo, nullptr, &m_forwardPipelineLayout));
    }

    static VkShaderModule createShaderModule(VkDevice device, const std::vector<char>& code) {
        const VkShaderModuleCreateInfo createInfo{
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = code.size(),
            .pCode = reinterpret_cast<const uint32_t*>(code.data()),
        };

        VkShaderModule shaderModule;
        VK_CHECK(vkCreateShaderModule(device, &createInfo, nullptr, &shaderModule));

        return shaderModule;
    }

    void createForwardPipelines() {
        const auto prepassVertShaderCode = Fs::readFile("shaders/a04/prepass.vert.spv");
        const auto prepassFragShaderCode = Fs::readFile("shaders/a04/prepass.frag.spv");
        const auto forwardVertShaderCode = Fs::readFile("shaders/a04/forward.vert.spv");
        const auto forwardFragShaderCode = Fs::readFile("shaders/a04/forward.frag.spv");

        const VkShaderModule prepassVertShaderModule = createShaderModule(m_app.getDevice(), prepassVertShaderCode);
        const VkShaderModule prepassFragShaderModule = createShaderModule(m_app.getDevice(), prepassFragShaderCode);
        const VkShaderModule forwardVertShaderModule = createShaderModule(m_app.getDevice(), forwardVertShaderCode);
        const VkShaderModule forwardFragShaderModule = createShaderModule(m_app.getDevice(), forwardFragShaderCode);

        const VkPipelineShaderStageCreateInfo prepassVertShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = prepassVertShaderModule,
            .pName = "main",
        };

        const VkPipelineShaderStageCreateInfo prepassFragShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = prepassFragShaderModule,
            .pName = "main",
        };

        const VkPipelineShaderStageCreateInfo forwardVertShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = forwardVertShaderModule,
            .pName = "main",
        };

        const VkPipelineShaderStageCreateInfo forwardFragShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = forwardFragShaderModule,
            .pName = "main",
        };

        const std::array bindingDescriptions{
            VkVertexInputBindingDescription{
                .binding = 0,
                .stride = sizeof(Scene::Vertex),
                .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
            },
        };

        const std::array prepassAttributeDescriptions{
            VkVertexInputAttributeDescription{
                .location = 0,
                .binding = 0,
                .format = VK_FORMAT_R32G32B32_SFLOAT,
                .offset = offsetof(Scene::Vertex, pos),
            },
            VkVertexInputAttributeDescription{
                .location = 1,
                .binding = 0,
                .format = VK_FORMAT_R32G32_SFLOAT,
                .offset = offsetof(Scene::Vertex, uv),
            },
        };

        const std::array forwardAtributeDescriptions{
            VkVertexInputAttributeDescription{
                .location = 0,
                .binding = 0,
                .format = VK_FORMAT_R32G32B32_SFLOAT,
                .offset = offsetof(Scene::Vertex, pos),
            },
            VkVertexInputAttributeDescription{
                .location = 1,
                .binding = 0,
                .format = VK_FORMAT_R32G32_SFLOAT,
                .offset = offsetof(Scene::Vertex, uv),
            },
            VkVertexInputAttributeDescription{
                .location = 2,
                .binding = 0,
                .format = VK_FORMAT_R32G32B32_SFLOAT,
                .offset = offsetof(Scene::Vertex, normal),
            },
            VkVertexInputAttributeDescription{
                .location = 3,
                .binding = 0,
                .format = VK_FORMAT_R32G32B32_SFLOAT,
                .offset = offsetof(Scene::Vertex, tangent),
            }
        };

        VkPipelineVertexInputStateCreateInfo vertexInputInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount = bindingDescriptions.size(),
            .pVertexBindingDescriptions = bindingDescriptions.data(),
            .vertexAttributeDescriptionCount = prepassAttributeDescriptions.size(),
            .pVertexAttributeDescriptions = prepassAttributeDescriptions.data(),
        };

        const VkPipelineInputAssemblyStateCreateInfo inputAssembly{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };

        const VkPipelineViewportStateCreateInfo viewportState{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1,
        };

        const VkPipelineRasterizationStateCreateInfo rasterizer{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth = 1.0f,
        };

        const VkPipelineMultisampleStateCreateInfo multisampling{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };

        VkPipelineDepthStencilStateCreateInfo depthStencilState{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        };

        VkPipelineColorBlendStateCreateInfo colorBlending{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        };

        const std::array dynamicStates = {
            VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE
        };

        const VkPipelineDynamicStateCreateInfo dynamicState{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = dynamicStates.size(),
            .pDynamicStates = dynamicStates.data(),
        };

        VkPipelineRenderingCreateInfo renderingInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .depthAttachmentFormat = FORMAT_DEPTH,
        };

        VkGraphicsPipelineCreateInfo pipelineInfo{
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext = &renderingInfo,
            .pVertexInputState = &vertexInputInfo,
            .pInputAssemblyState = &inputAssembly,
            .pViewportState = &viewportState,
            .pRasterizationState = &rasterizer,
            .pMultisampleState = &multisampling,
            .pDepthStencilState = &depthStencilState,
            .pColorBlendState = &colorBlending,
            .pDynamicState = &dynamicState,
            .layout = m_forwardPipelineLayout,
        };

        // ========== opaque prepass ==========

        depthStencilState.depthTestEnable = VK_TRUE;
        depthStencilState.depthWriteEnable = VK_TRUE;
        depthStencilState.depthCompareOp = VK_COMPARE_OP_GREATER;

        pipelineInfo.stageCount = 1;
        pipelineInfo.pStages = &prepassVertShaderStageInfo;

        VK_CHECK(vkCreateGraphicsPipelines(
            m_app.getDevice(), VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_prepassPipelineOpaque
        ));

        // ========== masked prepass ==========

        const std::array prepassShaderStages = {prepassVertShaderStageInfo, prepassFragShaderStageInfo};
        pipelineInfo.stageCount = prepassShaderStages.size();
        pipelineInfo.pStages = prepassShaderStages.data();

        VK_CHECK(vkCreateGraphicsPipelines(
            m_app.getDevice(), VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_prepassPipelineMask
        ));

        // ========== foward passes ==========

        vertexInputInfo.vertexAttributeDescriptionCount = forwardAtributeDescriptions.size();
        vertexInputInfo.pVertexAttributeDescriptions = forwardAtributeDescriptions.data();

        depthStencilState.depthWriteEnable = VK_FALSE;
        depthStencilState.depthCompareOp = VK_COMPARE_OP_EQUAL;

        std::array blendAttachments = {
            VkPipelineColorBlendAttachmentState{
                .blendEnable = VK_FALSE,
                .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT,
            },
            VkPipelineColorBlendAttachmentState{
                .blendEnable = VK_FALSE,
                .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT,
            },
        };

        colorBlending.attachmentCount = blendAttachments.size();
        colorBlending.pAttachments = blendAttachments.data();

        const std::array colorFormats = {FORMAT_COLOR, FORMAT_NORMAL};
        renderingInfo.colorAttachmentCount = colorFormats.size();
        renderingInfo.pColorAttachmentFormats = colorFormats.data();

        const std::array forwardShaderStages = {forwardVertShaderStageInfo, forwardFragShaderStageInfo};
        pipelineInfo.stageCount = forwardShaderStages.size();
        pipelineInfo.pStages = forwardShaderStages.data();

        // ========== opaque foward ==========

        VK_CHECK(vkCreateGraphicsPipelines(
            m_app.getDevice(), VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_forwardPipelineOpaque
        ));

        // ========== transparent foward ==========

        depthStencilState.depthCompareOp = VK_COMPARE_OP_GREATER;

        for (auto& blendAttachment : blendAttachments) {
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        }

        VK_CHECK(vkCreateGraphicsPipelines(
            m_app.getDevice(), VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_forwardPipelineBlend
        ));

        vkDestroyShaderModule(m_app.getDevice(), prepassVertShaderModule, nullptr);
        vkDestroyShaderModule(m_app.getDevice(), prepassFragShaderModule, nullptr);
        vkDestroyShaderModule(m_app.getDevice(), forwardVertShaderModule, nullptr);
        vkDestroyShaderModule(m_app.getDevice(), forwardFragShaderModule, nullptr);
    }

    void createComposeDescriptorSetLayout() {
        const std::array layoutBindings = {
            VkDescriptorSetLayoutBinding{
                .binding = 0,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
            },
            VkDescriptorSetLayoutBinding{
                .binding = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
            },
            VkDescriptorSetLayoutBinding{
                .binding = 2,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
            },
            VkDescriptorSetLayoutBinding{
                .binding = 3,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
            },
        };

        const VkDescriptorSetLayoutCreateInfo layoutInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = layoutBindings.size(),
            .pBindings = layoutBindings.data(),
        };

        VK_CHECK(vkCreateDescriptorSetLayout(m_app.getDevice(), &layoutInfo, nullptr, &m_composeDescriptorSetLayout));
    }

    void createComposePipelineLayout() {
        const VkPushConstantRange pushConstantRange{
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
            .offset = 0,
            .size = sizeof(ComposePushConstants),
        };

        const VkPipelineLayoutCreateInfo pipelineLayoutInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &m_composeDescriptorSetLayout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &pushConstantRange,
        };

        VK_CHECK(vkCreatePipelineLayout(m_app.getDevice(), &pipelineLayoutInfo, nullptr, &m_composePipelineLayout));
    }

    void createComposePipeline() {
        const auto vertShaderCode = Fs::readFile("shaders/a04/compose.vert.spv");
        const auto fragShaderCode = Fs::readFile("shaders/a04/compose.frag.spv");

        const VkShaderModule vertShaderModule = createShaderModule(m_app.getDevice(), vertShaderCode);
        const VkShaderModule fragShaderModule = createShaderModule(m_app.getDevice(), fragShaderCode);

        const VkPipelineShaderStageCreateInfo vertShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = vertShaderModule,
            .pName = "main",
        };

        const VkPipelineShaderStageCreateInfo fragShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = fragShaderModule,
            .pName = "main",
        };

        const std::array shaderStages = {
            vertShaderStageInfo,
            fragShaderStageInfo,
        };

        const VkPipelineVertexInputStateCreateInfo vertexInputInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        };

        const VkPipelineInputAssemblyStateCreateInfo inputAssembly{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };

        const VkPipelineViewportStateCreateInfo viewportState{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1,
        };

        const VkPipelineRasterizationStateCreateInfo rasterizer{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .lineWidth = 1.0f,
        };

        const VkPipelineMultisampleStateCreateInfo multisampling{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };

        const VkPipelineDepthStencilStateCreateInfo depthStencilState{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        };

        const VkPipelineColorBlendAttachmentState colorBlendAttachment{
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                              VK_COLOR_COMPONENT_A_BIT,
        };

        const VkPipelineColorBlendStateCreateInfo colorBlending{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments = &colorBlendAttachment,
        };

        const std::array dynamicStates = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};

        const VkPipelineDynamicStateCreateInfo dynamicState{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = dynamicStates.size(),
            .pDynamicStates = dynamicStates.data(),
        };

        const std::array colorFormats = {m_app.getRenderTargetFormat()};

        const VkPipelineRenderingCreateInfo renderingInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount = colorFormats.size(),
            .pColorAttachmentFormats = colorFormats.data(),
        };

        const VkGraphicsPipelineCreateInfo pipelineInfo{
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext = &renderingInfo,
            .stageCount = shaderStages.size(),
            .pStages = shaderStages.data(),
            .pVertexInputState = &vertexInputInfo,
            .pInputAssemblyState = &inputAssembly,
            .pViewportState = &viewportState,
            .pRasterizationState = &rasterizer,
            .pMultisampleState = &multisampling,
            .pDepthStencilState = &depthStencilState,
            .pColorBlendState = &colorBlending,
            .pDynamicState = &dynamicState,
            .layout = m_composePipelineLayout,
            .subpass = 0,
            .basePipelineHandle = VK_NULL_HANDLE,
        };

        VK_CHECK(
            vkCreateGraphicsPipelines(m_app.getDevice(), VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_composePipeline)
        );

        vkDestroyShaderModule(m_app.getDevice(), fragShaderModule, nullptr);
        vkDestroyShaderModule(m_app.getDevice(), vertShaderModule, nullptr);
    }

    void createColorResources() {
        const VkExtent2D extent = m_app.getRenderTargetExtent();

        // color image
        m_colorImage.init(
            m_app.getAllocator(),
            VK_IMAGE_TYPE_2D,
            FORMAT_COLOR,
            {extent.width, extent.height, 1},
            VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
        );

        const VkImageViewCreateInfo imageViewInfoColor{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = m_colorImage.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = FORMAT_COLOR,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        VK_CHECK(vkCreateImageView(m_app.getDevice(), &imageViewInfoColor, nullptr, &m_colorImageView));

        // normal image
        m_normalImage.init(
            m_app.getAllocator(),
            VK_IMAGE_TYPE_2D,
            FORMAT_NORMAL,
            {extent.width, extent.height, 1},
            VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
        );

        const VkImageViewCreateInfo imageViewInfoReflect{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = m_normalImage.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = FORMAT_NORMAL,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        VK_CHECK(vkCreateImageView(m_app.getDevice(), &imageViewInfoReflect, nullptr, &m_normalImageView));
    }

    void freeColorResources() {
        vkDestroyImageView(m_app.getDevice(), m_colorImageView, nullptr);
        m_colorImage.deinit(m_app.getAllocator());

        vkDestroyImageView(m_app.getDevice(), m_normalImageView, nullptr);
        m_normalImage.deinit(m_app.getAllocator());
    }

    void createDepthResources() {
        const VkExtent2D extent = m_app.getRenderTargetExtent();

        m_depthImage.init(
            m_app.getAllocator(),
            VK_IMAGE_TYPE_2D,
            FORMAT_DEPTH,
            {extent.width, extent.height, 1},
            VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
        );

        const VkImageViewCreateInfo imageViewInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = m_depthImage.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = FORMAT_DEPTH,
            .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
        };
        VK_CHECK(vkCreateImageView(m_app.getDevice(), &imageViewInfo, nullptr, &m_depthImageView));
    }

    void freeDepthResources() {
        vkDestroyImageView(m_app.getDevice(), m_depthImageView, nullptr);
        m_depthImage.deinit(m_app.getAllocator());
    }

    void createVertexBuffers() {
        // TODO: Assignment 4.1
        // Add the flags 'VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR' and
        // 'VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT' to the buffer creation.

        m_vertexBuffers.reserve(m_scene.meshes.size());

        for (const auto& mesh : m_scene.meshes) {
            const VkDeviceSize size = sizeof(mesh.vertices[0]) * mesh.vertices.size();

            m_vertexBuffers.push_back(uploadBufferWithStaging(
                mesh.vertices.data(),
                size,
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
            ));
        }
    }

    void createIndexBuffers() {
        // TODO: Assignment 4.1
        // Add the flags 'VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR' and
        // 'VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT' to the buffer creation.

        m_indexBuffers.reserve(m_scene.meshes.size());

        for (const auto& mesh : m_scene.meshes) {
            const VkDeviceSize size = sizeof(mesh.indices[0]) * mesh.indices.size();

            m_indexBuffers.push_back(uploadBufferWithStaging(
                mesh.indices.data(),
                size,
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
            ));
        }
    }

    void createTextures() {
        const VmaAllocator allocator = m_app.getAllocator();

        m_textureImages.reserve(m_scene.textures.size());
        m_textureImageViews.reserve(m_scene.textures.size());

        for (const auto& texture : m_scene.textures) {
            const uint8_t* imageData = texture.data.data();
            const VkDeviceSize imageSize = texture.data.size();
            const VkExtent3D extent = {texture.width, texture.height, 1};

            Image image = uploadImageWithStaging(
                imageData,
                imageSize,
                VK_IMAGE_TYPE_2D,
                texture.format,
                extent,
                VK_IMAGE_USAGE_SAMPLED_BIT,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                texture.mipLevels
            );

            // image view
            const VkImageViewCreateInfo viewInfo{
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = image.image,
                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                .format = texture.format,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, texture.mipLevels, 0, 1},
            };

            VkImageView imageView;
            VK_CHECK(vkCreateImageView(m_app.getDevice(), &viewInfo, nullptr, &imageView));

            m_textureImages.push_back(image);
            m_textureImageViews.push_back(imageView);
        }
    }

    void createTextureSampler() {
        const VkSamplerCreateInfo samplerInfo{
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_LINEAR,
            .minFilter = VK_FILTER_LINEAR,
            .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
            .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
            .mipLodBias = 0.f,
            .anisotropyEnable = VK_FALSE,
            .maxAnisotropy = 1.f,
            .compareEnable = VK_FALSE,
            .compareOp = VK_COMPARE_OP_ALWAYS,
            .minLod = 0.f,
            .maxLod = VK_LOD_CLAMP_NONE,
            .borderColor = VK_BORDER_COLOR_INT_OPAQUE_BLACK,
            .unnormalizedCoordinates = VK_FALSE,
        };

        VK_CHECK(vkCreateSampler(m_app.getDevice(), &samplerInfo, nullptr, &m_textureSampler))
    }

    void createMaterialBuffer() {
        std::vector<Material> materials(m_scene.materials.size());

        for (uint32_t i = 0; i < m_scene.materials.size(); i++) {
            const auto& mat = m_scene.materials[i];

            materials[i] = Material{
                .baseColor = glm::vec4(mat.colDiffuse, mat.opacity),
                .metallic = mat.metallic,
                .roughness = mat.roughness,

                .textureAlbedo = static_cast<int32_t>(mat.texDiffuseIdx.value_or(-1)),
                .textureMetalRough = static_cast<int32_t>(mat.texMetalRoughIdx.value_or(-1)),
                .textureNormal = static_cast<int32_t>(mat.texNormalIdx.value_or(-1)),
                .hasBakedAo = mat.hasBakedAo,

                .alphaMode = static_cast<uint32_t>(mat.alphaMode),
                .alphaCutoff = mat.alphaCutoff,
            };
        }

        m_materialsBuffer = uploadBufferWithStaging(
            materials.data(),
            materials.size() * sizeof(Material),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
        );
    }

    void createFrameUniformBuffers() {
        const uint32_t framesInFlight = m_app.getSwapchain().getMaxFramesInFlight();

        m_frameUniformBuffers.resize(framesInFlight);
        m_frameUniformBuffersMapped.resize(framesInFlight);

        for (uint32_t i = 0; i < framesInFlight; i++) {
            m_frameUniformBuffers[i].init(
                m_app.getAllocator(),
                sizeof(ForwardUniformBuffer),
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
            );

            VK_CHECK(
                vmaMapMemory(m_app.getAllocator(), m_frameUniformBuffers[i].allocation, &m_frameUniformBuffersMapped[i])
            );
        }
    }

    void createEnvironmentImage() {
        uint32_t w, h;
        std::vector<float> data;

        if (!Scene::loadHDRI("assets/kloofendal_48d_partly_cloudy_puresky_4k.hdr", data, w, h)) {
            fprintf(stderr, "Loading of environment map failed!");
            exit(1);
        }

        Image tempImage = uploadImageWithStaging(
            data.data(),
            data.size() * sizeof(float),
            VK_IMAGE_TYPE_2D,
            VK_FORMAT_R32G32B32A32_SFLOAT,
            {w, h, 1},
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            1
        );

        m_environmentImage.init(
            m_app.getAllocator(),
            VK_IMAGE_TYPE_2D,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            {w, h, 1},
            VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
        );

        VK_CHECK(m_app.executeSingleTimeCommand([&](VkCommandBuffer commandBuffer) {
            m_environmentImage.transitionLayout(
                commandBuffer,
                VK_FORMAT_R16G16B16A16_SFLOAT,
                VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
            );

            const VkImageBlit blit{
                .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .srcOffsets = {{0, 0, 0}, {static_cast<int32_t>(w), static_cast<int32_t>(h), 1}},
                .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .dstOffsets = {{0, 0, 0}, {static_cast<int32_t>(w), static_cast<int32_t>(h), 1}},
            };

            vkCmdBlitImage(
                commandBuffer,
                tempImage.image,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                m_environmentImage.image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                1,
                &blit,
                VK_FILTER_LINEAR
            );

            m_environmentImage.transitionLayout(
                commandBuffer,
                VK_FORMAT_R16G16B16A16_SFLOAT,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            );
        }));

        tempImage.deinit(m_app.getAllocator());

        // image view
        const VkImageViewCreateInfo viewInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = m_environmentImage.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = VK_FORMAT_R16G16B16A16_SFLOAT,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };

        VK_CHECK(vkCreateImageView(m_app.getDevice(), &viewInfo, nullptr, &m_environmentImageView));
    }

    void queryRaytraceProperties() {
        // TODO: Assignment 4.1
        // First, we have to query the driver for the ray tracing capabilities and implementation-specific limits
        // of the GPU, including required alignments and data sizes. Add two new member variables of type
        // 'VkPhysicalDeviceRayTracingPipelinePropertiesKHR' and 'VkPhysicalDeviceAccelerationStructurePropertiesKHR'.
        // These properties are queried through the 'pNext' chain of 'VkPhysicalDeviceProperties2'. Link the
        // property structs and query the driver for the capabilities and limits. You might want to print the
        // contents of these structs to the console to get a feel for what your GPU supports and requires.
        //
        // [ New functions: vkGetPhysicalDeviceProperties2 ]

        asProperties = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR,
        };
        rtProperties = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR,
            .pNext = &asProperties,
        };
        VkPhysicalDeviceProperties2 physicalDeviceProperties{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
            .pNext = &rtProperties,
        };
        vkGetPhysicalDeviceProperties2(m_app.getPhysicalDevice(), &physicalDeviceProperties);
        std::cout << "maxGeometryCount:                                           " << asProperties.maxGeometryCount << std::endl;
        std::cout << "maxInstanceCount:                                           " << asProperties.maxInstanceCount << std::endl;
        std::cout << "maxPrimitiveCount:                                          " << asProperties.maxPrimitiveCount << std::endl;
        std::cout << "maxPerStageDescriptorAccelerationStructures:                " << asProperties.maxPerStageDescriptorAccelerationStructures << std::endl;
        std::cout << "maxPerStageDescriptorUpdateAfterBindAccelerationStructures: " << asProperties.maxPerStageDescriptorUpdateAfterBindAccelerationStructures << std::endl;
        std::cout << "maxDescriptorSetAccelerationStructures:                     " << asProperties.maxDescriptorSetAccelerationStructures << std::endl;
        std::cout << "maxDescriptorSetUpdateAfterBindAccelerationStructures:      " << asProperties.maxDescriptorSetUpdateAfterBindAccelerationStructures << std::endl;
        std::cout << "minAccelerationStructureScratchOffsetAlignment:             " << asProperties.minAccelerationStructureScratchOffsetAlignment << std::endl;
        std::cout << "shaderGroupHandleSize:                                      " << rtProperties.shaderGroupHandleSize << std::endl;
        std::cout << "maxRayRecursionDepth:                                       " << rtProperties.maxRayRecursionDepth << std::endl;
        std::cout << "maxShaderGroupStride:                                       " << rtProperties.maxShaderGroupStride << std::endl;
        std::cout << "shaderGroupBaseAlignment:                                   " << rtProperties.shaderGroupBaseAlignment << std::endl;
        std::cout << "shaderGroupHandleCaptureReplaySize:                         " << rtProperties.shaderGroupHandleCaptureReplaySize << std::endl;
        std::cout << "maxRayDispatchInvocationCount:                              " << rtProperties.maxRayDispatchInvocationCount << std::endl;
        std::cout << "shaderGroupHandleAlignment:                                 " << rtProperties.shaderGroupHandleAlignment << std::endl;
        std::cout << "maxRayHitAttributeSize:                                     " << rtProperties.maxRayHitAttributeSize << std::endl;
    }

    void createBottomLevelAS() {
        // TODO: Assignment 4.1
        // Next, we will build the bottom-level acceleration structures for the scene meshes. Much of this logic will
        // also be used for the top-level acceleration structure, so it should be moved into the helper function
        // 'buildAccelerationStructure'.
        // Create both a 'VkAccelerationStructureGeometryKHR' and a 'VkAccelerationStructureBuildRangeInfoKHR' for
        // each mesh. Since the geometry type is 'VK_GEOMETRY_TYPE_TRIANGLES_KHR', the geometry data must be a
        // 'VkAccelerationStructureGeometryTrianglesDataKHR'. Populate the triangle data with the relevant data.
        // Finally, call 'buildAccelerationStructure' to build a bootom-level acceleration structure. Store the
        // output buffers and acceleration structure handles in new vectors.

        const uint32_t numMeshes = m_scene.meshes.size();

        blasBuffers.resize(numMeshes);
        blasHandles.resize(numMeshes);

        for(uint32_t i = 0; i < numMeshes; i++) {
            Scene::Mesh mesh = m_scene.meshes[i];

            VkBufferDeviceAddressInfo bufferDeviceAddressInfo{
                .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
                .pNext = nullptr,
                .buffer = m_vertexBuffers[i].buffer
            };
            VkDeviceAddress vertexBufferDeviceAddress = vkGetBufferDeviceAddress(m_app.getDevice(), &bufferDeviceAddressInfo);

            bufferDeviceAddressInfo = {
                .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
                .pNext = nullptr,
                .buffer = m_indexBuffers[i].buffer
            };
            VkDeviceAddress indexBufferDeviceAddress = vkGetBufferDeviceAddress(m_app.getDevice(), &bufferDeviceAddressInfo);

            VkAccelerationStructureGeometryTrianglesDataKHR asGeometryTrianglesData{
                .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
                .pNext = nullptr,
                .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
                .vertexData = VkDeviceOrHostAddressConstKHR{.deviceAddress = vertexBufferDeviceAddress},
                .vertexStride = sizeof(Scene::Vertex),
                .maxVertex = static_cast<uint32_t>(mesh.vertices.size()) - 1,
                .indexType = VK_INDEX_TYPE_UINT32,
                .indexData = VkDeviceOrHostAddressConstKHR{.deviceAddress = indexBufferDeviceAddress}
            };

            VkAccelerationStructureGeometryDataKHR asGeometryData = {
                .triangles = asGeometryTrianglesData
            };

            VkAccelerationStructureGeometryKHR asGeometry{
                .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
                .pNext = nullptr,
                .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
                .geometry = asGeometryData,
                .flags =  m_scene.materials[mesh.materialIdx].alphaMode == Scene::Material::AlphaMode::Opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : VkGeometryFlagsKHR(0)
            };

            VkAccelerationStructureBuildRangeInfoKHR asBuildRangeInfo{
                .primitiveCount = static_cast<uint32_t>(mesh.indices.size()) / 3,
                .primitiveOffset = 0,
                .firstVertex = 0,
                .transformOffset = 0
            };

            VK_CHECK(buildAccelerationStructure(
                VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                0,
                asGeometry,
                asBuildRangeInfo,
                blasBuffers[i],
                blasHandles[i]
            ));
        }
    }

    void createTopLevelAS() {
        // TODO: Assignment 4.1
        // Now, let's build the top-level acceleration structure that contains all of the instances of the bottom-
        // level acceleration structures. We will first need to upload the instance data to the GPU. Traverse the
        // nodes of the scene and add a 'VkAccelerationStructureInstanceKHR' to a vector for each element. The
        // transform is a 'VkTransformMatrixKHR', a 3x4 row-major matrix (glm is column-major!!!). For the
        // 'instanceCustomIndex' use the index of the mesh, which will later be used to obtain material and
        // geometry data in the ray tracing pipeline. Use '0xFF' for the visibility mask. If the mesh is
        // two-sided (indicated by the 'twosided' field of the material), disable back-face culling with the
        // flag 'VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR'. Finally, write the device address
        // of the BLAS buffer to 'accelerationStructureReference'. After filling the vector with all instances,
        // upload it to a device-local buffer for acceleration structure build input. Next, create a geometry
        // and build range info, this time for instances and have it reference your instance buffer. Finally,
        // call 'buildAccelerationStructure', this time with 'VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR'.
        // Store the TLAS buffer and handle as member variables.

        std::vector<VkAccelerationStructureInstanceKHR> asInstance;
        asInstance.reserve(m_scene.nodes.size());
        m_scene.traverseNodes([&](const glm::mat4& transform, uint32_t meshIdx){
            VkTransformMatrixKHR vkMatrix;
            std::memcpy(&vkMatrix, glm::value_ptr(glm::transpose(transform)), sizeof(VkTransformMatrixKHR));

            VkGeometryInstanceFlagsKHR flags = 0;
            if(m_scene.materials[m_scene.meshes[meshIdx].materialIdx].twosided) {
                flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            }

            VkAccelerationStructureDeviceAddressInfoKHR asDeviceAddressInfo{
                .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
                .pNext = nullptr,
                .accelerationStructure = blasHandles[meshIdx]
            };
            VkDeviceAddress deviceAddress = vkGetAccelerationStructureDeviceAddressKHR(m_app.getDevice(), &asDeviceAddressInfo);

            asInstance.push_back(VkAccelerationStructureInstanceKHR{
                .transform = vkMatrix,
                .instanceCustomIndex = meshIdx,
                .mask = 0xFF,
                .flags = flags,
                .accelerationStructureReference = deviceAddress
            });
        });

        Buffer asInstanceBuffer = uploadBufferWithStaging(asInstance.data(), asInstance.size() * sizeof(VkAccelerationStructureInstanceKHR), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);

        VkBufferDeviceAddressInfo bufferDeviceAddressInfo{
            .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .pNext = nullptr,
            .buffer = asInstanceBuffer.buffer
        };
        VkDeviceAddress deviceAddress = vkGetBufferDeviceAddress(m_app.getDevice(), &bufferDeviceAddressInfo);

        VkAccelerationStructureGeometryInstancesDataKHR asGeometryInstancesData{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
            .pNext = nullptr,
            .arrayOfPointers = VK_FALSE,
            .data = VkDeviceOrHostAddressConstKHR{.deviceAddress = deviceAddress}
        };

        VkAccelerationStructureGeometryDataKHR asGeometryData = {
            .instances = asGeometryInstancesData
        };

        VkAccelerationStructureGeometryKHR asGeometry{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
            .pNext = nullptr,
            .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
            .geometry = asGeometryData
        };

        VkAccelerationStructureBuildRangeInfoKHR asBuildRangeInfo{
            .primitiveCount = static_cast<uint32_t>(asInstance.size()),
            .primitiveOffset = 0,
            .firstVertex = 0,
            .transformOffset = 0
        };

        VK_CHECK(buildAccelerationStructure(
            VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
            0,
            asGeometry,
            asBuildRangeInfo,
            tlasBuffer,
            tlasHandle
        ));

        asInstanceBuffer.deinit(m_app.getAllocator());
    }

    VkResult buildAccelerationStructure(
        VkAccelerationStructureTypeKHR type,
        VkBuildAccelerationStructureFlagsKHR flags,
        const VkAccelerationStructureGeometryKHR& geometry,
        const VkAccelerationStructureBuildRangeInfoKHR& range,
        Buffer& outBuffer,
        VkAccelerationStructureKHR& outHandle
    ) {
        // TODO: Assignment 4.1
        // Start by partially filling a 'VkAccelerationStructureBuildGeometryInfoKHR'. Then, query the driver for
        // the relevant sizes, allocate an output buffer and a scratch buffer. Both must be device-local storage
        // buffers with device addresses enabled and 'VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR'.
        // Feel free to reduce allocations, by reusing the scratch buffer in subsequent builds.
        // Next, create the actual acceleration structure, which at this point is still empty. To build it, first
        // complete the build info with the acceleration structure handle and scratch buffer device address. Then,
        // exectue a single time command buffer with the command to build the acceleration structure. If you decide
        // to optimize this operation by building multiple acceleration structures in parallel, keep in mind that
        // they then can not share the same scratch buffer.
        //
        // [ New functions: vkGetAccelerationStructureBuildSizesKHR, vkCreateAccelerationStructureKHR,
        //                  vkCmdBuildAccelerationStructuresKHR ]

        VkAccelerationStructureBuildGeometryInfoKHR asBuildGeometryInfo{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
            .pNext = nullptr,
            .type = type,
            .flags = flags,
            .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
            .srcAccelerationStructure = VK_NULL_HANDLE,
            .geometryCount = 1,
            .pGeometries = &geometry,
            .ppGeometries = NULL
        };

        VkAccelerationStructureBuildSizesInfoKHR asBuildSizesInfoKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
            .pNext = nullptr
        };

        vkGetAccelerationStructureBuildSizesKHR(
            m_app.getDevice(),
            VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
            &asBuildGeometryInfo,
            &range.primitiveCount,
            &asBuildSizesInfoKHR
        );

        outBuffer.init(m_app.getAllocator(), asBuildSizesInfoKHR.accelerationStructureSize, VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        const VkDeviceSize scratchAlignment = asProperties.minAccelerationStructureScratchOffsetAlignment;

        Buffer scratchBuffer;
        scratchBuffer.init(m_app.getAllocator(), asBuildSizesInfoKHR.buildScratchSize + scratchAlignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        VkAccelerationStructureCreateInfoKHR asCreateInfo{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
            .pNext = nullptr,
            .createFlags = 0,
            .buffer = outBuffer.buffer,
            .offset = 0,
            .size = asBuildSizesInfoKHR.accelerationStructureSize,
            .type = type,
            .deviceAddress = 0
        };
        VK_CHECK(vkCreateAccelerationStructureKHR(m_app.getDevice(), &asCreateInfo, nullptr, &outHandle));

        asBuildGeometryInfo.dstAccelerationStructure = outHandle;

        VkBufferDeviceAddressInfo bufferDeviceAddressInfo{
            .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .pNext = nullptr,
            .buffer = scratchBuffer.buffer
        };
        VkDeviceAddress scratchBufferDeviceAddress = (vkGetBufferDeviceAddress(m_app.getDevice(), &bufferDeviceAddressInfo) + scratchAlignment - 1) & ~(scratchAlignment - 1);

        VkDeviceOrHostAddressKHR scratchBufferDeviceOrHostAddress{
            .deviceAddress = scratchBufferDeviceAddress
        };
        asBuildGeometryInfo.scratchData = scratchBufferDeviceOrHostAddress;

        VkResult result = m_app.executeSingleTimeCommand([&](VkCommandBuffer commandBuffer){
            // Synchronization:
            // - Geometry upload or compute → BLAS build
            // - BLAS build → TLAS build
            const VkMemoryBarrier2 barrier{
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT |
                                VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT |
                                 VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                .dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT |
                                 VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR,
            };
            const VkDependencyInfo pDependencyInfo{
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .memoryBarrierCount = 1,
                .pMemoryBarriers = &barrier
            };
            vkCmdPipelineBarrier2(commandBuffer, &pDependencyInfo);

            const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
            vkCmdBuildAccelerationStructuresKHR(commandBuffer, 1, &asBuildGeometryInfo, &pRange);

            // Synchronization:
            // - TLAS build → shaders that trace rays
            if(type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) {
                const VkMemoryBarrier2 traceBarrier{
                    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                    .srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                    .srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                    .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                    VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                    .dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR,
                };
                const VkDependencyInfo traceDependency{
                    .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                    .memoryBarrierCount = 1,
                    .pMemoryBarriers = &traceBarrier,
                };
                vkCmdPipelineBarrier2(commandBuffer, &traceDependency);
            }
        });

        scratchBuffer.deinit(m_app.getAllocator());

        return result;
    }

    void createRaytraceDescriptorSetLayout() {
        // TODO: Assignment 4.3
        // Create a descriptor set layout for the ray tracing pipeline with the following descriptors:
        // | Binding | Type                   | Count | Stages | Description                      |
        // | ------- | ---------------------- | ----- | ------ | -------------------------------- |
        // | 0       | acceleration structure | 1     | all    | TLAS                             |
        // | 1       | storage image          | 1     | raygen | output image                     |
        // | 2       | combined image sampler | 1     | raygen | rendered reflection normal image |
        // | 3       | combined image sampler | 1     | raygen | rendered depth image             |
        // | 4       | combined image sampler | 1     | miss   | environment map                  |

        const std::array layoutBindings = {
            VkDescriptorSetLayoutBinding{
                .binding = 0,
                .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_ALL
            },
            VkDescriptorSetLayoutBinding{
                .binding = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_RAYGEN_BIT_KHR
            },
            VkDescriptorSetLayoutBinding{
                .binding = 2,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_RAYGEN_BIT_KHR
            },
            VkDescriptorSetLayoutBinding{
                .binding = 3,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_RAYGEN_BIT_KHR
            },
            VkDescriptorSetLayoutBinding{
                .binding = 4,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_MISS_BIT_KHR
            },
            VkDescriptorSetLayoutBinding{
                .binding = 5,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR
            },
            VkDescriptorSetLayoutBinding{
                .binding = 6,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = static_cast<uint32_t>(m_scene.textures.size()),
                .stageFlags = VK_SHADER_STAGE_ANY_HIT_BIT_KHR | VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR
            }
        };

        const VkDescriptorSetLayoutCreateInfo layoutInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = layoutBindings.size(),
            .pBindings = layoutBindings.data(),
        };

        VK_CHECK(vkCreateDescriptorSetLayout(m_app.getDevice(), &layoutInfo, nullptr, &m_raytraceDescriptorSetLayout));

        // TODO: Assignment 4.5
        // Add these descriptors to the layout for mesh and material data:
        //  | Binding | Type                   | Count | Stages      | Description                      |
        //  | ------- | ---------------------- | ----- | ----------- | -------------------------------- |
        //  | 5       | storage buffer         | 1     | chit / ahit | material data                    |
        //  | 6       | combined image sampler | n_tex | chit / ahit | material textures                |
        // The storage buffer is a dynamically sized array of vertex, index, and material pointers. The second
        // descriptor is an array of all the textures used by the scene.
        //
        // Additionally, we will require a second per-frame descriptor set for the ray tracing pipeline. This
        // will hold just a single uniform buffer containing the lighting parameters for the closest hit shader.
        // Create this descriptor set layout here as well.

        VkDescriptorSetLayoutBinding descriptorSetLayoutBinding{
            .binding = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR
        };

        const VkDescriptorSetLayoutCreateInfo frameLayoutInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 1,
            .pBindings = &descriptorSetLayoutBinding,
        };

        VK_CHECK(vkCreateDescriptorSetLayout(m_app.getDevice(), &frameLayoutInfo, nullptr, &m_raytraceClosestHitDescriptorSetLayout));
    }

    void createRaytracePipelineLayout() {
        // TODO: Assignment 4.3
        // Create a pipeline layout for the ray tracing pipeline with the above descriptor set layout
        // and a push constant range for 'RtxPushConstants' in the raygen shader.

        // TODO: Assignment 4.5
        // Add the second per-frame descriptor set layout to the pipeline layout.

        const VkPushConstantRange pushConstantRange{
            .stageFlags = VK_SHADER_STAGE_RAYGEN_BIT_KHR,
            .offset = 0,
            .size = sizeof(RtxPushConstants)
        };

        const std::array setLayouts{m_raytraceDescriptorSetLayout, m_raytraceClosestHitDescriptorSetLayout};

        const VkPipelineLayoutCreateInfo pipelineLayoutInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = setLayouts.size(),
            .pSetLayouts = setLayouts.data(),
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &pushConstantRange,
        };

        VK_CHECK(vkCreatePipelineLayout(m_app.getDevice(), &pipelineLayoutInfo, nullptr, &m_raytracePipelineLayout));
    }

    void createRaytracePipeline() {
        // TODO: Assignment 4.3
        // First, create a shader module and a 'VkPipelineShaderStageCreateInfo' for each of the ray trace shaders.
        // Then, create an array of these shader stage infos. Next, fill three 'VkRayTracingShaderGroupCreateInfoKHR'
        // for the shader groups, two general groups for ray generation and miss shaders, and one hit group for the
        // closest hit shader. Then, use the shader stages and shader groups to create the ray tracing pipeline.
        // You may set the maximum recursion depth to one.
        //
        // [ New functions: vkCreateRayTracingPipelinesKHR ]

        // TODO: Assignment 4.6
        // Add a second miss shader for shadow rays ('rayshadow.rmiss'). Create another shader module, shader stage,
        // and shader group, and add them to the pipeline creation. It is most convenient if the shadow miss group
        // is situated right after the miss shader group.

        // TODO: Assignment 4.7
        // Add another stage for the anyhit shader. There is no need to add another shader group. Simply set the
        // 'anyHitShader' field for the existing hit group. As the shader is added to an existing group, there
        // is no need to update the shader binding table.

        const auto raychitShaderCode = Fs::readFile("shaders/a04/raychit.rchit.spv");
        const auto raygenShaderCode = Fs::readFile("shaders/a04/raygen.rgen.spv");
        const auto raymissShaderCode = Fs::readFile("shaders/a04/raymiss.rmiss.spv");
        const auto rayshadowShaderCode = Fs::readFile("shaders/a04/rayshadow.rmiss.spv");
        const auto rayahitShaderCode = Fs::readFile("shaders/a04/rayahit.rahit.spv");

        const VkShaderModule raychitShaderModule = createShaderModule(m_app.getDevice(), raychitShaderCode);
        const VkShaderModule raygenShaderModule = createShaderModule(m_app.getDevice(), raygenShaderCode);
        const VkShaderModule raymissShaderModule = createShaderModule(m_app.getDevice(), raymissShaderCode);
        const VkShaderModule rayshadowShaderModule = createShaderModule(m_app.getDevice(), rayshadowShaderCode);
        const VkShaderModule rayahitShaderModule = createShaderModule(m_app.getDevice(), rayahitShaderCode);

        const VkPipelineShaderStageCreateInfo raychitShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR,
            .module = raychitShaderModule,
            .pName = "main"
        };

        const VkPipelineShaderStageCreateInfo raygenShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR,
            .module = raygenShaderModule,
            .pName = "main"
        };

        const VkPipelineShaderStageCreateInfo raymissShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_MISS_BIT_KHR,
            .module = raymissShaderModule,
            .pName = "main"
        };

        const VkPipelineShaderStageCreateInfo rayshadowShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_MISS_BIT_KHR,
            .module = rayshadowShaderModule,
            .pName = "main"
        };

        const VkPipelineShaderStageCreateInfo rayahitShaderStageInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_ANY_HIT_BIT_KHR,
            .module = rayahitShaderModule,
            .pName = "main"
        };

        const std::array shaderStages = {
            raychitShaderStageInfo,
            raygenShaderStageInfo,
            raymissShaderStageInfo,
            rayshadowShaderStageInfo,
            rayahitShaderStageInfo
        };

        const std::array rayTracingShaderGroupCreateInfoKHR = {
            VkRayTracingShaderGroupCreateInfoKHR{
                .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
                .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR,
                .generalShader = 1,
                .closestHitShader = VK_SHADER_UNUSED_KHR,
                .anyHitShader = VK_SHADER_UNUSED_KHR,
                .intersectionShader = VK_SHADER_UNUSED_KHR
            },
            VkRayTracingShaderGroupCreateInfoKHR{
                .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
                .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR,
                .generalShader = 2,
                .closestHitShader = VK_SHADER_UNUSED_KHR,
                .anyHitShader = VK_SHADER_UNUSED_KHR,
                .intersectionShader = VK_SHADER_UNUSED_KHR
            },
            VkRayTracingShaderGroupCreateInfoKHR{
                .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
                .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR,
                .generalShader = 3,
                .closestHitShader = VK_SHADER_UNUSED_KHR,
                .anyHitShader = VK_SHADER_UNUSED_KHR,
                .intersectionShader = VK_SHADER_UNUSED_KHR
            },
            VkRayTracingShaderGroupCreateInfoKHR{
                .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
                .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR,
                .generalShader = VK_SHADER_UNUSED_KHR,
                .closestHitShader = 0,
                .anyHitShader = 4,
                .intersectionShader = VK_SHADER_UNUSED_KHR
            }
        };

        m_rayTracingGroupCount = rayTracingShaderGroupCreateInfoKHR.size();

       const VkRayTracingPipelineCreateInfoKHR rayTracingPipelineCreateInfoKHR{
            .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR,
            .stageCount = shaderStages.size(),
            .pStages = shaderStages.data(),
            .groupCount = rayTracingShaderGroupCreateInfoKHR.size(),
            .pGroups = rayTracingShaderGroupCreateInfoKHR.data(),
            .maxPipelineRayRecursionDepth = 2,
            .layout = m_raytracePipelineLayout
       };

        VK_CHECK(vkCreateRayTracingPipelinesKHR(m_app.getDevice(), VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &rayTracingPipelineCreateInfoKHR,
            nullptr, &m_raytracePipeline));

        vkDestroyShaderModule(m_app.getDevice(), raychitShaderModule, nullptr);
        vkDestroyShaderModule(m_app.getDevice(), raygenShaderModule, nullptr);
        vkDestroyShaderModule(m_app.getDevice(), raymissShaderModule, nullptr);
        vkDestroyShaderModule(m_app.getDevice(), rayshadowShaderModule, nullptr);
        vkDestroyShaderModule(m_app.getDevice(), rayahitShaderModule, nullptr);
    }

    void createRaytraceShaderBindingTable() {
        // TODO: Assignment 4.3
        // Next, we will create the shader binding table, so the ray tracer knows which shaders to call during
        // traversal. For now this table will be rather simple, as we only have the three required base shaders.
        //
        // First, we will query the GPU for the handles for our previously created ray tracing shader groups.
        // Their size is given in bytes by the 'shaderGroupHandleSize' field of the ray tracing pipeline properties.
        // Create a vector with enough space for our shader groups and ask the driver to fill the vector using
        // 'vkGetRayTracingShaderGroupHandlesKHR'.
        //
        // Next, we have to write these handles to a GPU buffer, which is then used as the shader binding table.
        // The layout will be as follows:
        //            | ------------------------|
        // region 0 : | raygen handle + padding |
        // region 1 : | miss handle   + padding |
        // region 2 : | hit handle    + padding |
        //            | ------------------------|
        // The GPU has alignment requirements for both the handles and the entire groups, given by the fields
        // 'shaderGroupHandleAlignment' and 'shaderGroupBaseAlignment' of the ray tracing pipeline properties.
        // First, calculate the total size of the table and the offsets of the handles while following the
        // alignment requirements. You may use the helper function 'alignUp'.
        // Then, create a buffer for the table with usage 'VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR' and
        // device addresses enabled. It is up to you if you want to use a staging buffer or make the SBT
        // buffer host visible. Finally, write the group handles to the buffer, using the previously calculated
        // offsets.
        //
        // Lastly, we need to fill three 'VkStridedDeviceAddressRegionKHR' which are passed to the ray trace
        // command to tell the GPU where these groups are in the SBT. The first three regions are for the
        // raygen, miss and hit handles. We are not using the last group, which is for callable shaders, so
        // we can leave it zeroed out. Fill the device addresses of the first three regions with the start
        // addresses of the groups. You can use the device address of the SBT buffer and the previously calculated
        // offsets to obtain these. The sizes and strides of the regions are the size of one handle aligned
        // to the group handle alignment.
        //
        // [ New functions: vkGetRayTracingShaderGroupHandlesKHR ]

        // TODO: Assignment 4.6
        // Add the fourth group handle to the shader binding table. The new layout should be as follows:
        //            | ---------------------------------------------|
        // region 0 : | raygen handle + padding                      |
        // region 1 : | miss handle   + shadow miss handle + padding |
        // region 2 : | hit handle    + padding                      |
        //            | ---------------------------------------------|
        // This effectively doubles the size of the miss region and changes the offset of the hit region.
        // Keep in mind that the locations of the shader group handles queried from the driver also change
        // depending on how you updated the pipeline creation.

        const uint32_t shaderGroupHandleSize = rtProperties.shaderGroupHandleSize;
        std::vector<std::byte> shaderGroups(m_rayTracingGroupCount * shaderGroupHandleSize);
        VK_CHECK(vkGetRayTracingShaderGroupHandlesKHR(m_app.getDevice(), m_raytracePipeline, 0, m_rayTracingGroupCount, m_rayTracingGroupCount * shaderGroupHandleSize, shaderGroups.data()));

        const uint32_t shaderGroupHandleAlignment = rtProperties.shaderGroupHandleAlignment;
        const uint32_t shaderGroupBaseAlignment = rtProperties.shaderGroupBaseAlignment;
        const uint32_t stride = alignUp(shaderGroupHandleSize, shaderGroupHandleAlignment);
        std::vector<uint32_t> offsets(4);
        // raygen handle
        offsets[0] = 0;
        // miss handle
        offsets[1] = alignUp(offsets[0] + stride, shaderGroupBaseAlignment);
        // shadow miss handle
        offsets[2] = offsets[1] + stride;
        // hit handle
        offsets[3] = alignUp(offsets[2] + stride, shaderGroupBaseAlignment);
        const uint32_t size = alignUp(offsets[m_rayTracingGroupCount - 1] + stride, shaderGroupBaseAlignment);
        rayTracingBuffer.init(m_app.getAllocator(), static_cast<VkDeviceSize>(size), VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        void* mapped;
        VK_CHECK(vmaMapMemory(m_app.getAllocator(), rayTracingBuffer.allocation, &mapped));
        for(size_t i = 0; i < m_rayTracingGroupCount; i++) {
            std::memcpy(static_cast<std::byte*>(mapped) + offsets[i], static_cast<std::byte*>(shaderGroups.data()) + i * shaderGroupHandleSize, shaderGroupHandleSize);
        }
        vmaUnmapMemory(m_app.getAllocator(), rayTracingBuffer.allocation);

        VkBufferDeviceAddressInfo bufferDeviceAddressInfo{
            .sType  = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .buffer = rayTracingBuffer.buffer
        };
        VkDeviceAddress deviceAddress = vkGetBufferDeviceAddress(m_app.getDevice(), &bufferDeviceAddressInfo);

        // raygen handle
        regions.push_back(VkStridedDeviceAddressRegionKHR{
            .deviceAddress = deviceAddress + offsets[0],
            .stride = stride,
            .size = stride
        });
        // miss + shadow handle
        regions.push_back(VkStridedDeviceAddressRegionKHR{
            .deviceAddress = deviceAddress + offsets[1],
            .stride = stride,
            .size = 2 * stride
        });
        // hit handle
        regions.push_back(VkStridedDeviceAddressRegionKHR{
            .deviceAddress = deviceAddress + offsets[3],
            .stride = stride,
            .size = stride
        });
        // callable shader
        regions.push_back(VkStridedDeviceAddressRegionKHR{
            .deviceAddress = 0,
            .stride = 0,
            .size = 0
        });
    }

    void createRaytraceTargetImage() {
        const VkExtent2D extent = m_app.getRenderTargetExtent();

        m_raytraceTargetImage.init(
            m_app.getAllocator(),
            VK_IMAGE_TYPE_2D,
            FORMAT_COLOR,
            {extent.width, extent.height, 1},
            VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
        );

        const VkImageViewCreateInfo viewInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = m_raytraceTargetImage.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = FORMAT_COLOR,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        VK_CHECK(vkCreateImageView(m_app.getDevice(), &viewInfo, nullptr, &m_raytraceTargetImageView));

        m_app.executeSingleTimeCommand([&](VkCommandBuffer commandBuffer) {
            m_raytraceTargetImage.transitionLayout(
                commandBuffer, FORMAT_COLOR, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            );
        });
    }

    void freeRaytraceTargetImage() {
        vkDestroyImageView(m_app.getDevice(), m_raytraceTargetImageView, nullptr);
        m_raytraceTargetImage.deinit(m_app.getAllocator());
    }

    void createRaytraceMeshBuffer() {
        // TODO: Assignment 4.5
        // Create a vector with one `RtxMesh` per mesh. Fill it with the addresses for the entry in the material
        // buffer, and the base addresses for the vertex and index buffer. The materials buffer is already created
        // in `createMaterialBuffer` for the rasterizer and will be simply reused here. Calculte the material
        // address from the material buffers base address and the material index. Then upload the rtx mesh buffer
        // to a device local storage buffer. The custom index we set for the BLAS instances will then correspond
        // with the index of the respective `RtxMesh` in this mesh buffer.

        VkBufferDeviceAddressInfo bufferDeviceAddressInfo{
            .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .pNext = nullptr,
            .buffer = m_materialsBuffer.buffer
        };
        VkDeviceAddress materialDeviceAddress = vkGetBufferDeviceAddress(m_app.getDevice(), &bufferDeviceAddressInfo);

        std::vector<RtxMesh> meshes(m_scene.meshes.size());
        for(uint32_t i = 0; i < m_scene.meshes.size(); i++) {
            meshes[i].materialBufferAddress = materialDeviceAddress + m_scene.meshes[i].materialIdx * sizeof(Material);

            bufferDeviceAddressInfo = {
                .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
                .pNext = nullptr,
                .buffer = m_vertexBuffers[i].buffer
            };
            VkDeviceAddress vertexBufferDeviceAddress = vkGetBufferDeviceAddress(m_app.getDevice(), &bufferDeviceAddressInfo);

            meshes[i].vertexBufferAddress = vertexBufferDeviceAddress;

            bufferDeviceAddressInfo = {
                .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
                .pNext = nullptr,
                .buffer = m_indexBuffers[i].buffer
            };
            VkDeviceAddress indexBufferDeviceAddress = vkGetBufferDeviceAddress(m_app.getDevice(), &bufferDeviceAddressInfo);

            meshes[i].indexBufferAddress = indexBufferDeviceAddress;
        }

        m_rtxMeshBuffer = uploadBufferWithStaging(meshes.data(), meshes.size() * sizeof(RtxMesh), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    }

    void createDescriptorPool() {
        // Hint: there should already be enough descriptors and sets allocated for this assignment.

        const uint32_t numMaterials = m_scene.materials.size();
        const uint32_t numTextures = m_scene.textures.size();
        const uint32_t framesInFlight = m_app.getSwapchain().getMaxFramesInFlight();

        const std::array poolSizes = {
            VkDescriptorPoolSize{
                .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .descriptorCount = framesInFlight * 3, // 2x forward + 1x rtx
            },
            VkDescriptorPoolSize{
                .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = numTextures * 2 + 4 + 4, // numTextures (forward + rtx) + rtx + compose
            },
            VkDescriptorPoolSize{
                .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .descriptorCount = 1, // rtx
            },
            VkDescriptorPoolSize{
                .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .descriptorCount = 2, // forward + rtx
            },
            VkDescriptorPoolSize{
                .type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
                .descriptorCount = framesInFlight + 1, // forward + rtx
            }
        };

        const VkDescriptorPoolCreateInfo poolInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = 1 /*mat*/ + framesInFlight /*frame*/ + 1 /*tonemap*/ + 1 + framesInFlight /*rtx*/,
            .poolSizeCount = poolSizes.size(),
            .pPoolSizes = poolSizes.data(),
        };

        VK_CHECK(vkCreateDescriptorPool(m_app.getDevice(), &poolInfo, nullptr, &m_descriptorPool));
    }

    void createFrameDescriptorSets() {
        // TODO: Assignment 4.2
        // Write the top-level acceleration structure to the per-frame descriptor sets. As acceleration structures
        // are an extension, there is no default field to pass them to the descriptor set write. Instead, link
        // a 'VkWriteDescriptorSetAccelerationStructureKHR' instance through the 'pNext' field of the descriptor
        // set write.

        const uint32_t framesInFlight = m_app.getSwapchain().getMaxFramesInFlight();

        const std::vector<VkDescriptorSetLayout> layouts(framesInFlight, m_forwardFrameDescriptorSetLayout);

        const VkDescriptorSetAllocateInfo allocInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = m_descriptorPool,
            .descriptorSetCount = framesInFlight,
            .pSetLayouts = layouts.data(),
        };

        m_frameDescriptorSets.resize(framesInFlight);
        VK_CHECK(vkAllocateDescriptorSets(m_app.getDevice(), &allocInfo, m_frameDescriptorSets.data()));

        for (uint32_t i = 0; i < framesInFlight; i++) {
            const VkDescriptorBufferInfo bufferInfoVert{
                .buffer = m_frameUniformBuffers[i].buffer,
                .offset = offsetof(ForwardUniformBuffer, viewProj),
                .range = offsetof(ForwardUniformBuffer, camPos) - offsetof(ForwardUniformBuffer, viewProj),
            };

            const VkDescriptorBufferInfo bufferInfoFrag{
                .buffer = m_frameUniformBuffers[i].buffer,
                .offset = offsetof(ForwardUniformBuffer, camPos),
                .range = sizeof(ForwardUniformBuffer) - offsetof(ForwardUniformBuffer, camPos),
            };

            const VkWriteDescriptorSetAccelerationStructureKHR writeDescriptorSetAccelerationStructureKHR{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
                .accelerationStructureCount = 1,
                .pAccelerationStructures = &tlasHandle
            };

            const std::array descriptorWrites = {
                VkWriteDescriptorSet{
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = m_frameDescriptorSets[i],
                    .dstBinding = 0,
                    .dstArrayElement = 0,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                    .pBufferInfo = &bufferInfoVert,
                },
                VkWriteDescriptorSet{
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = m_frameDescriptorSets[i],
                    .dstBinding = 1,
                    .dstArrayElement = 0,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                    .pBufferInfo = &bufferInfoFrag,
                },
                VkWriteDescriptorSet{
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .pNext = &writeDescriptorSetAccelerationStructureKHR,
                    .dstSet = m_frameDescriptorSets[i],
                    .dstBinding = 2,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
                }
            };

            vkUpdateDescriptorSets(m_app.getDevice(), descriptorWrites.size(), descriptorWrites.data(), 0, nullptr);
        }
    }

    void createMaterialDescriptorSet() {
        const uint32_t numMaterials = m_scene.materials.size();

        const VkDescriptorSetAllocateInfo allocInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = m_descriptorPool,
            .descriptorSetCount = 1,
            .pSetLayouts = &m_forwardMaterialDescriptorSetLayout,
        };
        VK_CHECK(vkAllocateDescriptorSets(m_app.getDevice(), &allocInfo, &m_materialsDescriptorSet));

        const VkDescriptorBufferInfo bufferInfo{
            .buffer = m_materialsBuffer.buffer,
            .offset = 0,
            .range = VK_WHOLE_SIZE,
        };

        std::vector<VkDescriptorImageInfo> imageInfosTextures(m_scene.textures.size());
        for (uint32_t i = 0; i < m_scene.textures.size(); i++) {
            imageInfosTextures[i] = {
                .sampler = m_textureSampler,
                .imageView = m_textureImageViews[i],
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
        }

        const std::array descriptorWrites = {
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_materialsDescriptorSet,
                .dstBinding = 0,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pBufferInfo = &bufferInfo,
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_materialsDescriptorSet,
                .dstBinding = 1,
                .dstArrayElement = 0,
                .descriptorCount = static_cast<uint32_t>(imageInfosTextures.size()),
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = imageInfosTextures.data(),
            },
        };

        vkUpdateDescriptorSets(m_app.getDevice(), descriptorWrites.size(), descriptorWrites.data(), 0, nullptr);
    }

    void createComposeDescriptorSet() {
        const VkDescriptorSetAllocateInfo allocInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = m_descriptorPool,
            .descriptorSetCount = 1,
            .pSetLayouts = &m_composeDescriptorSetLayout,
        };

        VK_CHECK(vkAllocateDescriptorSets(m_app.getDevice(), &allocInfo, &m_composeDescriptorSet));

        updateComposeDescriptorSet();
    }

    void updateComposeDescriptorSet() {
        const VkDescriptorImageInfo imageInfoColor{
            .sampler = m_textureSampler,
            .imageView = m_colorImageView,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };

        const VkDescriptorImageInfo imageInfoReflection{
            .sampler = m_textureSampler,
            .imageView = m_raytraceTargetImageView,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };

        const VkDescriptorImageInfo imageInfoDepth{
            .sampler = m_textureSampler,
            .imageView = m_depthImageView,
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
        };

        const VkDescriptorImageInfo imageInfoEnvironment{
            .sampler = m_textureSampler,
            .imageView = m_environmentImageView,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };

        const std::array descriptorWrites = {
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_composeDescriptorSet,
                .dstBinding = 0,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfoColor,
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_composeDescriptorSet,
                .dstBinding = 1,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfoReflection,
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_composeDescriptorSet,
                .dstBinding = 2,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfoDepth,
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_composeDescriptorSet,
                .dstBinding = 3,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfoEnvironment,
            },
        };

        vkUpdateDescriptorSets(m_app.getDevice(), descriptorWrites.size(), descriptorWrites.data(), 0, nullptr);
    }

    void createRaytraceDescriptorSets() {
        const uint32_t framesInFlight = m_app.getSwapchain().getMaxFramesInFlight();

        // TODO: Assignment 4.3
        // Create one descriptor set for the ray tracing pipeline. As this descriptor set uses images which
        // change on resize, the writing of these is seperated into 'updateRaytraceDescriptorSet'. Implement
        // that function and call it here after allocating the descriptor set.

        std::vector<VkDescriptorSetLayout> layouts(framesInFlight, m_raytraceClosestHitDescriptorSetLayout);
        layouts.insert(layouts.begin(), m_raytraceDescriptorSetLayout);

        VkDescriptorSetAllocateInfo allocInfo {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = m_descriptorPool,
            .descriptorSetCount = static_cast<uint32_t>(layouts.size()),
            .pSetLayouts = layouts.data()
        };

        m_raytraceDescriptorSets.resize(1 + framesInFlight);

        VK_CHECK(vkAllocateDescriptorSets(m_app.getDevice(), &allocInfo, m_raytraceDescriptorSets.data()));

        updateRaytraceDescriptorSet();

        // TODO: Assignment 4.5
        // Now, create the per-frame descriptor sets for the ray tracing pipeline. Then, write the uniform
        // buffers to them. You may simply reuse the per-frame uniform buffers from the rasterization pipeline,
        // as they contain all the necessary information for lighting in the closest hit shader.

        for(uint32_t i = 0; i < framesInFlight; i++) {
            const VkDescriptorBufferInfo descriptorBufferInfo{
                .buffer = m_frameUniformBuffers[i].buffer,
                .offset = offsetof(ForwardUniformBuffer, camPos),
                .range = VK_WHOLE_SIZE
            };

            VkWriteDescriptorSet writeDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_raytraceDescriptorSets[1 + i],
                .dstBinding = 0,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .pBufferInfo = &descriptorBufferInfo
            };

            vkUpdateDescriptorSets(m_app.getDevice(), 1, &writeDescriptorSet, 0, nullptr);
        }
    }

    void updateRaytraceDescriptorSet() {
        // TODO: Assignment 4.3
        // Write the acceleration structure, storage image (m_raytraceTargetImageView), reflection normal
        // (m_reflectNormalImageView), depth (m_depthImageView), and environment (m_environmentImageView)
        // image views and samplers to the ray trace descriptor set. Keep in mind that a storage image
        // does not need a sampler.

        // TODO: Assignment 4.5
        // Additionally, write the 'RtxMesh' storage buffer and texture array to this descriptor set. Now, for
        // the first time, set the 'descriptorCount' field of the descriptor set write to a value greater than
        // one in order to write multiple textures as an array to one descriptor.

        const VkWriteDescriptorSetAccelerationStructureKHR writeDescriptorSetAccelerationStructureKHR{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
            .accelerationStructureCount = 1,
            .pAccelerationStructures = &tlasHandle
        };

        const VkDescriptorImageInfo imageInfoRaytrace{
            .imageView = m_raytraceTargetImageView,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL
        };

        const VkDescriptorImageInfo imageInfoReflectionNormal{
            .sampler = m_textureSampler,
            .imageView = m_normalImageView,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        };

        const VkDescriptorImageInfo imageInfoDepth{
            .sampler = m_textureSampler,
            .imageView = m_depthImageView,
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
        };

        const VkDescriptorImageInfo imageInfoEnvironment{
            .sampler = m_textureSampler,
            .imageView = m_environmentImageView,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        };

        const VkDescriptorBufferInfo bufferInfo{
            .buffer = m_rtxMeshBuffer.buffer,
            .offset = 0,
            .range = VK_WHOLE_SIZE
        };

        std::vector<VkDescriptorImageInfo> imageInfoMaterialTextures(m_scene.textures.size());
        for(uint32_t i = 0; i < m_scene.textures.size(); i++){
            imageInfoMaterialTextures[i].sampler = m_textureSampler;
            imageInfoMaterialTextures[i].imageView = m_textureImageViews[i];
            imageInfoMaterialTextures[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        };

        const std::array descriptorWrites = {
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = &writeDescriptorSetAccelerationStructureKHR,
                .dstSet = m_raytraceDescriptorSets[0],
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_raytraceDescriptorSets[0],
                .dstBinding = 1,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .pImageInfo = &imageInfoRaytrace
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_raytraceDescriptorSets[0],
                .dstBinding = 2,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfoReflectionNormal
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_raytraceDescriptorSets[0],
                .dstBinding = 3,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfoDepth
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_raytraceDescriptorSets[0],
                .dstBinding = 4,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfoEnvironment
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_raytraceDescriptorSets[0],
                .dstBinding = 5,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pBufferInfo = &bufferInfo
            },
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = m_raytraceDescriptorSets[0],
                .dstBinding = 6,
                .dstArrayElement = 0,
                .descriptorCount = static_cast<uint32_t>(imageInfoMaterialTextures.size()),
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = imageInfoMaterialTextures.data()
            }
        };

        vkUpdateDescriptorSets(m_app.getDevice(), descriptorWrites.size(), descriptorWrites.data(), 0, nullptr);
    }

    //--------------------------------------------------------------------------------------------------

    void recordCommandBuffer(VkCommandBuffer commandBuffer) {
        const uint32_t currentFrame = m_app.getSwapchain().getCurrentFrameIdx();
        const VkExtent2D extent = m_app.getRenderTargetExtent();

        updateFrameUniformBuffer(currentFrame);

        // ============================== setup ==============================

        {
            m_drawListOpaque.clear();
            m_drawListMask.clear();
            m_drawListBlend.clear();

            m_scene.traverseNodes([&](const glm::mat4& transform, uint32_t meshIdx) {
                switch (m_scene.materials[m_scene.meshes[meshIdx].materialIdx].alphaMode) {
                case Scene::Material::AlphaMode::Opaque:
                    m_drawListOpaque.push_back({transform, meshIdx});
                    break;
                case Scene::Material::AlphaMode::Mask:
                    m_drawListMask.push_back({transform, meshIdx});
                    break;
                case Scene::Material::AlphaMode::Blend:
                    m_drawListBlend.push_back({transform, meshIdx});
                    break;
                }
            });

            std::sort(m_drawListBlend.begin(), m_drawListBlend.end(), [&](const auto& a, const auto& b) {
                const glm::vec3 da = glm::vec3(a.transform[3]) - m_app.getCameraPos();
                const glm::vec3 db = glm::vec3(b.transform[3]) - m_app.getCameraPos();
                return glm::dot(da, da) > glm::dot(db, db);
            });

            const VkViewport viewport{
                .x = 0.0f,
                .y = 0.0f,
                .width = static_cast<float>(extent.width),
                .height = static_cast<float>(extent.height),
                .minDepth = 0.0f,
                .maxDepth = 1.0f,
            };
            vkCmdSetViewport(commandBuffer, 0, 1, &viewport);

            const VkRect2D scissor{
                .offset = {0, 0},
                .extent = extent,
            };
            vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        }

        // ============================== prepass ==============================

        {
            const std::array imageBarriers = {
                // depth attachment: previous frame compose -> depth attachment
                VkImageMemoryBarrier2{
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                    .srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                    .srcAccessMask = VK_ACCESS_2_NONE,
                    .dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
                    .dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                    .newLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = m_depthImage.image,
                    .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
                },
            };

            const VkDependencyInfo dependencyInfo{
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .imageMemoryBarrierCount = imageBarriers.size(),
                .pImageMemoryBarriers = imageBarriers.data(),
            };

            vkCmdPipelineBarrier2(commandBuffer, &dependencyInfo);

            const VkRenderingAttachmentInfo depthAttachment{
                VkRenderingAttachmentInfo{
                    .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                    .imageView = m_depthImageView,
                    .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                    .clearValue = {.depthStencil = {0.f, 0}},
                },
            };

            const VkRenderingInfo renderingInfo{
                .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                .renderArea = {{0, 0}, extent},
                .layerCount = 1,
                .colorAttachmentCount = 0,
                .pDepthAttachment = &depthAttachment,
            };

            vkCmdBeginRendering(commandBuffer, &renderingInfo);

            vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_prepassPipelineOpaque);

            vkCmdBindDescriptorSets(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                m_forwardPipelineLayout,
                0,
                1,
                &m_frameDescriptorSets[currentFrame],
                0,
                nullptr
            );

            for (const auto& node : m_drawListOpaque) {
                makeDrawCall(commandBuffer, node.transform, node.meshIdx);
            }

            vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_prepassPipelineMask);

            vkCmdBindDescriptorSets(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                m_forwardPipelineLayout,
                1,
                1,
                &m_materialsDescriptorSet,
                0,
                nullptr
            );

            for (const auto& node : m_drawListMask) {
                makeDrawCall(commandBuffer, node.transform, node.meshIdx);
            }

            vkCmdEndRendering(commandBuffer);
        }

        // ============================== main pass ==============================

        {
            const std::array imageBarriers = {
                // hdr color attachment: previous frame compose -> color attachment
                VkImageMemoryBarrier2{
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                    .srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                    .srcAccessMask = VK_ACCESS_2_NONE,
                    .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                    .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = m_colorImage.image,
                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
                },
                // normal attachment: previous frame ray trace -> color attachment
                VkImageMemoryBarrier2{
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                    .srcStageMask = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                    .srcAccessMask = VK_ACCESS_2_NONE,
                    .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                    .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = m_normalImage.image,
                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
                },
                // depth attachment: depth prepass -> depth attachment
                VkImageMemoryBarrier2{
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                    .srcStageMask =
                        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    .srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    .dstStageMask =
                        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    .dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    .oldLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                    .newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = m_depthImage.image,
                    .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
                },
            };

            const VkDependencyInfo dependencyInfo{
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .imageMemoryBarrierCount = imageBarriers.size(),
                .pImageMemoryBarriers = imageBarriers.data(),
            };

            vkCmdPipelineBarrier2(commandBuffer, &dependencyInfo);

            const std::array colorAttachments = {
                VkRenderingAttachmentInfo{
                    .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                    .imageView = m_colorImageView,
                    .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                    .clearValue = {.color = {0.f, 0.f, 0.f, 1.f}},
                },
                VkRenderingAttachmentInfo{
                    .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                    .imageView = m_normalImageView,
                    .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                    .clearValue = {.color = {0.f, 0.f, 0.f, 1.f}},
                },
            };

            const VkRenderingAttachmentInfo depthAttachment{
                VkRenderingAttachmentInfo{
                    .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                    .imageView = m_depthImageView,
                    .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                },
            };

            const VkRenderingInfo renderingInfo{
                .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                .renderArea = {{0, 0}, extent},
                .layerCount = 1,
                .colorAttachmentCount = colorAttachments.size(),
                .pColorAttachments = colorAttachments.data(),
                .pDepthAttachment = &depthAttachment,
            };

            vkCmdBeginRendering(commandBuffer, &renderingInfo);

            vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_forwardPipelineOpaque);

            const std::array descriptorSets = {m_frameDescriptorSets[currentFrame], m_materialsDescriptorSet};
            vkCmdBindDescriptorSets(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                m_forwardPipelineLayout,
                0,
                descriptorSets.size(),
                descriptorSets.data(),
                0,
                nullptr
            );

            for (const auto& node : m_drawListOpaque) {
                makeDrawCall(commandBuffer, node.transform, node.meshIdx);
            }

            for (const auto& node : m_drawListMask) {
                makeDrawCall(commandBuffer, node.transform, node.meshIdx);
            }

            vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_forwardPipelineBlend);

            for (const auto& node : m_drawListBlend) {
                makeDrawCall(commandBuffer, node.transform, node.meshIdx);
            }

            vkCmdEndRendering(commandBuffer);
        }
    }

    void makeDrawCall(VkCommandBuffer commandBuffer, const glm::mat4& model, uint32_t meshIdx) {
        const auto& mesh = m_scene.meshes[meshIdx];
        const auto& vertexBuffer = m_vertexBuffers[meshIdx];
        const auto& indexBuffer = m_indexBuffers[meshIdx];

        const size_t numIndices = mesh.indices.size();
        const uint32_t materialIdx = mesh.materialIdx;

        const ForwardPushConstants pc{
            .model = model,
            .normal = glm::inverseTranspose(glm::mat3(model)),
            .materialIdx = materialIdx,
        };
        vkCmdPushConstants(
            commandBuffer,
            m_forwardPipelineLayout,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            0,
            sizeof(pc),
            &pc
        );

        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer.buffer, &offset);

        vkCmdBindIndexBuffer(commandBuffer, indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);

        const bool twosided = m_scene.materials[materialIdx].twosided;
        vkCmdSetCullMode(commandBuffer, twosided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT);

        vkCmdDrawIndexed(commandBuffer, numIndices, 1, 0, 0, 0);
    }

    void updateFrameUniformBuffer(uint32_t currentFrame) {
        const ForwardUniformBuffer ubo{
            .viewProj = reverseZ(m_app.getProjMat()) * m_app.getViewMat(),

            .camPos = glm::vec4(m_app.getCameraPos(), 0.f),
            .sunDir = glm::vec4(m_sunDir, 0.f),
            .sunCol = glm::vec4(m_sunCol, 0.f),
            .sunIntensity = m_sunIntensity,
            .ambientColor = m_ambientColor,
            .ambientIntensity = m_ambientIntensity,
        };

        std::memcpy(m_frameUniformBuffersMapped[currentFrame], &ubo, sizeof(ubo));
    }

    void recordCommandBufferTrace(VkCommandBuffer commandBuffer) {
        // TODO: Assignment 4.3
        // First, it's time for some synchronization. As we are using dynamic rendering and no render passes,
        // all synchronization and image layout changes are up to us. You will need three memory barriers before
        // dispatching the ray tracer: one for `m_raytraceTargetImage`, which was read by the the previous frames
        // compose fragment shader, and one each for `m_normalImage` and `m_depthImage` which was just written by
        // the current frames forward pass. Think about what pipeline stages, access masks, and image layouts
        // you need in each barrier for safe and optimal synchronization.
        //
        // You will also have to add synchronization between the ray tracing pass and the subsequent compose pass
        // in `recordCommandBufferCompose`.
        //
        // Then, bind the ray tracing pipeline. Then, bind the descriptor set and update the push constants.
        // Finally, start the ray tracing with the previously calculated regions and dimensions [w,h,1].
        //
        // [ New functions: vkCmdPipelineBarrier2, vkCmdTraceRaysKHR ]

        // TODO: Assignment 4.5
        // Additionally, bind the per-frame descriptor set.

        const std::array imageBarriers = {
            // previous frame compose fragment shader -> ray tracer
            VkImageMemoryBarrier2{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                .srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
                .dstStageMask = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                .dstAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = m_raytraceTargetImage.image,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
            },
            // hdr color image: forward render pass -> ray tracer
            VkImageMemoryBarrier2{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                .dstStageMask = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                .newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = m_normalImage.image,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
            },
            // depth image: forward render pass -> ray tracer
            VkImageMemoryBarrier2{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                .srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                .dstStageMask = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                .newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = m_depthImage.image,
                .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}
            },
        };

        const VkDependencyInfo dependencyInfo{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = imageBarriers.size(),
            .pImageMemoryBarriers = imageBarriers.data(),
        };

        vkCmdPipelineBarrier2(commandBuffer, &dependencyInfo);

        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, m_raytracePipeline);

        std::array descriptorSets{m_raytraceDescriptorSets[0], m_raytraceDescriptorSets[1 + m_app.getSwapchain().getCurrentFrameIdx()]};

        vkCmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR,
            m_raytracePipelineLayout,
            0,
            descriptorSets.size(),
            descriptorSets.data(),
            0,
            nullptr
        );

        const RtxPushConstants pushConstants{
            .viewProjInv = glm::inverse(m_app.getProjMat() * m_app.getViewMat())
        };

        vkCmdPushConstants(
            commandBuffer,
            m_raytracePipelineLayout,
            VK_SHADER_STAGE_RAYGEN_BIT_KHR,
            0,
            sizeof(RtxPushConstants),
            &pushConstants
        );

        const VkExtent2D extent = m_app.getRenderTargetExtent();
        vkCmdTraceRaysKHR(commandBuffer, &regions[0], &regions[1], &regions[2], &regions[3], static_cast<float>(extent.width), static_cast<float>(extent.height), 1.f);
    }

    void recordCommandBufferCompose(VkCommandBuffer commandBuffer) {
        const VkExtent2D extent = m_app.getRenderTargetExtent();

        // TODO: Assignment 4.3
        // Add a barrier for `m_raytraceTargetImage` between the ray tracing pipeline and the compose pass.
        // You can remove the barrier for `m_depthImage` here, or change its source stage, access mask and
        // image layouts, as the depth image is now already transitioned between the forward pass and the
        // ray tracing pass.

        const std::array imageBarriers = {
            // render target image: previous frame ui & present -> color attachment
            VkImageMemoryBarrier2{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .srcAccessMask = VK_ACCESS_2_NONE,
                .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = m_app.getRenderTargetImage(),
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            },
            // hdr color image: forward render pass -> fragment shader
            VkImageMemoryBarrier2{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
                .newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = m_colorImage.image,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            },
            // ray tracing pipeline -> the compose pass
            VkImageMemoryBarrier2{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
                .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                .newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = m_raytraceTargetImage.image,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            },
        };

        const VkDependencyInfo dependencyInfo{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = imageBarriers.size(),
            .pImageMemoryBarriers = imageBarriers.data(),
        };

        vkCmdPipelineBarrier2(commandBuffer, &dependencyInfo);

        const VkRenderingAttachmentInfo colorAttachment = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = m_app.getRenderTargetImageView(),
            .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        };

        const VkRenderingInfo renderingInfo{
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea = {{0, 0}, extent},
            .layerCount = 1,
            .colorAttachmentCount = 1,
            .pColorAttachments = &colorAttachment,
        };

        vkCmdBeginRendering(commandBuffer, &renderingInfo);

        const VkViewport viewport{
            .x = 0.0f,
            .y = 0.0f,
            .width = static_cast<float>(extent.width),
            .height = static_cast<float>(extent.height),
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        vkCmdSetViewport(commandBuffer, 0, 1, &viewport);

        const VkRect2D scissor{
            .offset = {0, 0},
            .extent = extent,
        };
        vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_composePipeline);

        const ComposePushConstants pushConstants{
            .viewProjInv = glm::inverse(m_app.getProjMat() * m_app.getViewMat()),
        };
        vkCmdPushConstants(
            commandBuffer,
            m_composePipelineLayout,
            VK_SHADER_STAGE_FRAGMENT_BIT,
            0,
            sizeof(pushConstants),
            &pushConstants
        );

        vkCmdBindDescriptorSets(
            commandBuffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            m_composePipelineLayout,
            0,
            1,
            &m_composeDescriptorSet,
            0,
            nullptr
        );

        vkCmdDraw(commandBuffer, 3, 1, 0, 0);

        vkCmdEndRendering(commandBuffer);

        const VkImageMemoryBarrier2 outputBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
            .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = m_app.getRenderTargetImage(),
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };

        const VkDependencyInfo outputDependencyInfo{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &outputBarrier,
        };

        vkCmdPipelineBarrier2(commandBuffer, &outputDependencyInfo);
    }

    //--------------------------------------------------------------------------------------------------

    void buildUi() {
        ImGui::Text("Scene '%s'", m_scene.name.c_str());
        ImGui::Separator();
        ImGui::Text("Nodes     : %d", static_cast<uint32_t>(m_scene.nodes.size()));
        ImGui::Text("Meshes    : %d", static_cast<uint32_t>(m_scene.meshes.size()));
        ImGui::Text("Materials : %d", static_cast<uint32_t>(m_scene.materials.size()));
        ImGui::Text("Textures  : %d", static_cast<uint32_t>(m_scene.textures.size()));

        ImGui::NewLine();

        if (ImGui::Checkbox("Debug Plane", &m_enableDebugPlane)) {
            if (m_enableDebugPlane && m_scene.nodes[0].children.back() != m_debugPlaneNodeIdx) {
                m_scene.nodes[0].children.push_back(m_debugPlaneNodeIdx);
            }
            if (!m_enableDebugPlane && m_scene.nodes[0].children.back() == m_debugPlaneNodeIdx) {
                m_scene.nodes[0].children.pop_back();
            }
        }
    }

    //--------------------------------------------------------------------------------------------------

    Buffer uploadBufferWithStaging(const void* data, VkDeviceSize size, VkBufferUsageFlags usage) {
        const VmaAllocator allocator = m_app.getAllocator();

        Buffer stagingBuffer{};
        VK_CHECK(stagingBuffer.init(
            allocator,
            size,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
        ));

        void* mapped;
        VK_CHECK(vmaMapMemory(allocator, stagingBuffer.allocation, &mapped));
        std::memcpy(mapped, data, size);
        vmaUnmapMemory(allocator, stagingBuffer.allocation);

        Buffer resultBuffer{};
        VK_CHECK(resultBuffer.init(
            allocator,
            size,
            usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, // required for copy
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
        ));

        VK_CHECK(m_app.executeSingleTimeCommand([&](VkCommandBuffer commandBuffer) {
            const VkBufferCopy copyRegion{.size = size};
            vkCmdCopyBuffer(commandBuffer, stagingBuffer.buffer, resultBuffer.buffer, 1, &copyRegion);
        }));

        stagingBuffer.deinit(allocator);

        return resultBuffer;
    }

    Image uploadImageWithStaging(
        const void* data,
        VkDeviceSize size,
        VkImageType imageType,
        VkFormat format,
        VkExtent3D extent,
        VkImageUsageFlags usage,
        VkImageLayout finalLayout,
        uint32_t mipLevels
    ) {
        const VmaAllocator allocator = m_app.getAllocator();

        Buffer stagingBuffer{};
        VK_CHECK(stagingBuffer.init(
            allocator,
            size,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
        ));

        void* mapped;
        VK_CHECK(vmaMapMemory(allocator, stagingBuffer.allocation, &mapped));
        std::memcpy(mapped, data, size);
        vmaUnmapMemory(allocator, stagingBuffer.allocation);

        Image resultImage{};
        VK_CHECK(resultImage.init(
            allocator,
            imageType,
            format,
            extent,
            VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL,
            usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            mipLevels
        ));

        VK_CHECK(m_app.executeSingleTimeCommand([&](VkCommandBuffer commandBuffer) {
            const auto transferLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            resultImage.transitionLayout(commandBuffer, format, VK_IMAGE_LAYOUT_UNDEFINED, transferLayout, mipLevels);

            const VkBufferImageCopy region{
                .bufferOffset = 0,
                .bufferRowLength = 0,
                .bufferImageHeight = 0,
                .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .imageOffset = {0, 0, 0},
                .imageExtent = extent,
            };
            vkCmdCopyBufferToImage(commandBuffer, stagingBuffer.buffer, resultImage.image, transferLayout, 1, &region);

            generateMipmaps(commandBuffer, resultImage, finalLayout, extent.width, extent.height, mipLevels);
        }));

        stagingBuffer.deinit(allocator);

        return resultImage;
    }

    void generateMipmaps(
        VkCommandBuffer commandBuffer,
        const Image& image,
        VkImageLayout finalLayout,
        uint32_t width,
        uint32_t height,
        uint32_t mipLevels
    ) {
        VkImageMemoryBarrier barrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image.image,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };

        VkImageBlit blit{
            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1},
            .srcOffsets = {{0, 0, 0}, {1, 1, 1}},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1},
            .dstOffsets = {{0, 0, 0}, {1, 1, 1}},
        };

        int32_t mipWidth = width;
        int32_t mipHeight = height;

        for (uint32_t i = 1; i < mipLevels; i++) {
            barrier.subresourceRange.baseMipLevel = i - 1;

            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

            vkCmdPipelineBarrier(
                commandBuffer,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                0,
                0,
                nullptr,
                0,
                nullptr,
                1,
                &barrier
            );

            const int32_t nextMipWidth = (mipWidth > 1) ? mipWidth / 2 : 1;
            const int32_t nextMipHeight = (mipHeight > 1) ? mipHeight / 2 : 1;

            blit.srcSubresource.mipLevel = i - 1;
            blit.srcOffsets[1].x = mipWidth;
            blit.srcOffsets[1].y = mipHeight;

            blit.dstSubresource.mipLevel = i;
            blit.dstOffsets[1].x = nextMipWidth;
            blit.dstOffsets[1].y = nextMipHeight;

            vkCmdBlitImage(
                commandBuffer,
                image.image,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                image.image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                1,
                &blit,
                VK_FILTER_LINEAR
            );

            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.newLayout = finalLayout;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

            vkCmdPipelineBarrier(
                commandBuffer,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                0,
                0,
                nullptr,
                0,
                nullptr,
                1,
                &barrier
            );

            mipWidth = nextMipWidth;
            mipHeight = nextMipHeight;
        }

        barrier.subresourceRange.baseMipLevel = mipLevels - 1;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = finalLayout;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        vkCmdPipelineBarrier(
            commandBuffer,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0,
            0,
            nullptr,
            0,
            nullptr,
            1,
            &barrier
        );
    }

    // only valid if alignment is power of two
    uint32_t alignUp(uint32_t size, uint32_t alignment) { return (size + alignment - 1) & ~(alignment - 1); };

    static glm::mat4 reverseZ(const glm::mat4& m) { return glm::row(m, 2, glm::row(m, 3) - glm::row(m, 2)); }
};

//--------------------------------------------------------------------------------------------------

int main() {
    Assignment app;
    app.init();
    app.run();
    app.deinit();

    return EXIT_SUCCESS;
}
