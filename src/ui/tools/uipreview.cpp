// uipreview — renders every canned camui scene to PNG with the real Vulkan
// backend (MoltenVK on macOS), off-screen, over a stand-in background, and
// builds contact sheets that place each native render beside its approved
// mock-up reference (docs/ui/ref/).
//
//   uipreview [--out DIR] [--only SCENE] [--diff]
//
// Writes DIR/<scene>_<w>x<h>.png for every scene at 1280x800 @1 and
// 2560x1600 @2 (plus the mock-up screens at 1280x720, 1024x768 and
// 1920x1200 @1.5), and DIR/contact_*.png.
#include "camui/vk_renderer.h"
#include "tools/scenes.h"

#include <vulkan/vulkan.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

using namespace camui;

#define CHECK(x)                                                                                                       \
	do {                                                                                                           \
		VkResult r_ = (x);                                                                                     \
		if (r_ != VK_SUCCESS) {                                                                                \
			std::fprintf(stderr, "uipreview: %s failed (%d)\n", #x, (int)r_);                              \
			std::exit(1);                                                                                  \
		}                                                                                                      \
	} while (0)

namespace {

struct Image {
	int w = 0, h = 0;
	std::vector<uint8_t> px;  // RGBA8
};

bool load_png(const std::string &path, Image *out)
{
	int w, h, n;
	uint8_t *d = stbi_load(path.c_str(), &w, &h, &n, 4);
	if (!d) return false;
	out->w = w;
	out->h = h;
	out->px.assign(d, d + (size_t)w * h * 4);
	stbi_image_free(d);
	return true;
}

bool save_png(const std::string &path, const Image &img)
{
	return stbi_write_png(path.c_str(), img.w, img.h, 4, img.px.data(), img.w * 4) != 0;
}

// ─── Vulkan off-screen context ─────────────────────────────────────────────

struct Gpu {
	VkInstance inst = VK_NULL_HANDLE;
	VkPhysicalDevice phys = VK_NULL_HANDLE;
	VkDevice dev = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	uint32_t family = 0;
	VkCommandPool pool = VK_NULL_HANDLE;
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	VkFence fence = VK_NULL_HANDLE;
	VkRenderPass pass = VK_NULL_HANDLE;
	VkPhysicalDeviceMemoryProperties mp{};

	uint32_t mem(uint32_t bits, VkMemoryPropertyFlags f)
	{
		for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
			if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & f) == f) return i;
		std::fprintf(stderr, "uipreview: no memory type\n");
		std::exit(1);
	}

	void init()
	{
		uint32_t n = 0;
		vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
		std::vector<VkExtensionProperties> exts(n);
		vkEnumerateInstanceExtensionProperties(nullptr, &n, exts.data());
		std::vector<const char *> want;
		bool portability = false;
		for (auto &e : exts)
			if (!std::strcmp(e.extensionName, "VK_KHR_portability_enumeration")) portability = true;
		if (portability) want.push_back("VK_KHR_portability_enumeration");
		VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
		app.pApplicationName = "uipreview";
		app.apiVersion = VK_API_VERSION_1_1;
		VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
		ii.pApplicationInfo = &app;
		ii.enabledExtensionCount = (uint32_t)want.size();
		ii.ppEnabledExtensionNames = want.data();
		if (portability) ii.flags |= 0x00000001;  // VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR
		CHECK(vkCreateInstance(&ii, nullptr, &inst));
		uint32_t pc = 0;
		vkEnumeratePhysicalDevices(inst, &pc, nullptr);
		if (!pc) {
			std::fprintf(stderr, "uipreview: no Vulkan device\n");
			std::exit(1);
		}
		std::vector<VkPhysicalDevice> pds(pc);
		vkEnumeratePhysicalDevices(inst, &pc, pds.data());
		phys = pds[0];
		vkGetPhysicalDeviceMemoryProperties(phys, &mp);
		uint32_t qc = 0;
		vkGetPhysicalDeviceQueueFamilyProperties(phys, &qc, nullptr);
		std::vector<VkQueueFamilyProperties> qf(qc);
		vkGetPhysicalDeviceQueueFamilyProperties(phys, &qc, qf.data());
		for (uint32_t i = 0; i < qc; i++)
			if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
				family = i;
				break;
			}
		uint32_t dn = 0;
		vkEnumerateDeviceExtensionProperties(phys, nullptr, &dn, nullptr);
		std::vector<VkExtensionProperties> dexts(dn);
		vkEnumerateDeviceExtensionProperties(phys, nullptr, &dn, dexts.data());
		std::vector<const char *> dwant;
		for (auto &e : dexts)
			if (!std::strcmp(e.extensionName, "VK_KHR_portability_subset")) dwant.push_back("VK_KHR_portability_subset");
		float prio = 1;
		VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
		qi.queueFamilyIndex = family;
		qi.queueCount = 1;
		qi.pQueuePriorities = &prio;
		VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
		di.queueCreateInfoCount = 1;
		di.pQueueCreateInfos = &qi;
		di.enabledExtensionCount = (uint32_t)dwant.size();
		di.ppEnabledExtensionNames = dwant.data();
		CHECK(vkCreateDevice(phys, &di, nullptr, &dev));
		vkGetDeviceQueue(dev, family, 0, &queue);
		VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
		pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		pi.queueFamilyIndex = family;
		CHECK(vkCreateCommandPool(dev, &pi, nullptr, &pool));
		VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
		ai.commandPool = pool;
		ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		ai.commandBufferCount = 1;
		CHECK(vkAllocateCommandBuffers(dev, &ai, &cmd));
		VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
		CHECK(vkCreateFence(dev, &fi, nullptr, &fence));

		// The host's pass, as the app would have it: one RGBA8 colour attachment.
		VkAttachmentDescription a{};
		a.format = VK_FORMAT_R8G8B8A8_UNORM;
		a.samples = VK_SAMPLE_COUNT_1_BIT;
		a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		a.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
		VkSubpassDescription sp{};
		sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		sp.colorAttachmentCount = 1;
		sp.pColorAttachments = &ref;
		VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
		rp.attachmentCount = 1;
		rp.pAttachments = &a;
		rp.subpassCount = 1;
		rp.pSubpasses = &sp;
		CHECK(vkCreateRenderPass(dev, &rp, nullptr, &pass));
	}

	void begin()
	{
		vkResetCommandBuffer(cmd, 0);
		VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		CHECK(vkBeginCommandBuffer(cmd, &bi));
	}
	void submit()
	{
		CHECK(vkEndCommandBuffer(cmd));
		VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
		si.commandBufferCount = 1;
		si.pCommandBuffers = &cmd;
		CHECK(vkQueueSubmit(queue, 1, &si, fence));
		CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
		vkResetFences(dev, 1, &fence);
	}

	struct Tex {
		VkImage img = VK_NULL_HANDLE;
		VkDeviceMemory mem = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		int w = 0, h = 0;
	};

	Tex texture(const Image &src)
	{
		Tex t;
		t.w = src.w;
		t.h = src.h;
		VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		ii.imageType = VK_IMAGE_TYPE_2D;
		ii.format = VK_FORMAT_R8G8B8A8_UNORM;
		ii.extent = {(uint32_t)src.w, (uint32_t)src.h, 1};
		ii.mipLevels = 1;
		ii.arrayLayers = 1;
		ii.samples = VK_SAMPLE_COUNT_1_BIT;
		ii.tiling = VK_IMAGE_TILING_OPTIMAL;
		ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		CHECK(vkCreateImage(dev, &ii, nullptr, &t.img));
		VkMemoryRequirements req;
		vkGetImageMemoryRequirements(dev, t.img, &req);
		VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		ai.allocationSize = req.size;
		ai.memoryTypeIndex = mem(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		CHECK(vkAllocateMemory(dev, &ai, nullptr, &t.mem));
		vkBindImageMemory(dev, t.img, t.mem, 0);
		VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		vi.image = t.img;
		vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
		vi.format = ii.format;
		vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		CHECK(vkCreateImageView(dev, &vi, nullptr, &t.view));

		VkBuffer sb;
		VkDeviceMemory sm;
		buffer(src.px.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &sb, &sm);
		void *p;
		vkMapMemory(dev, sm, 0, VK_WHOLE_SIZE, 0, &p);
		std::memcpy(p, src.px.data(), src.px.size());
		vkUnmapMemory(dev, sm);
		begin();
		barrier(t.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
		        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
		VkBufferImageCopy c{};
		c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		c.imageExtent = {(uint32_t)src.w, (uint32_t)src.h, 1};
		vkCmdCopyBufferToImage(cmd, sb, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
		barrier(t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
		submit();
		vkDestroyBuffer(dev, sb, nullptr);
		vkFreeMemory(dev, sm, nullptr);
		return t;
	}
	void free_tex(Tex &t)
	{
		vkDestroyImageView(dev, t.view, nullptr);
		vkDestroyImage(dev, t.img, nullptr);
		vkFreeMemory(dev, t.mem, nullptr);
		t = Tex{};
	}

	void buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *b, VkDeviceMemory *m)
	{
		VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
		bi.size = size;
		bi.usage = usage;
		CHECK(vkCreateBuffer(dev, &bi, nullptr, b));
		VkMemoryRequirements req;
		vkGetBufferMemoryRequirements(dev, *b, &req);
		VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		ai.allocationSize = req.size;
		ai.memoryTypeIndex =
		    mem(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
		CHECK(vkAllocateMemory(dev, &ai, nullptr, m));
		vkBindBufferMemory(dev, *b, *m, 0);
	}

	void barrier(VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da,
	             VkPipelineStageFlags ss, VkPipelineStageFlags ds)
	{
		VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.oldLayout = from;
		b.newLayout = to;
		b.srcAccessMask = sa;
		b.dstAccessMask = da;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = img;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		vkCmdPipelineBarrier(cmd, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
	}
};

// Render one frame of `ui` (already updated) over `bg` into an RGBA image.
Image render(Gpu &g, VkRenderer &r, Ui &ui, const DrawList &dl, float bg_aspect)
{
	int w = dl.width, h = dl.height;
	VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ii.imageType = VK_IMAGE_TYPE_2D;
	ii.format = VK_FORMAT_R8G8B8A8_UNORM;
	ii.extent = {(uint32_t)w, (uint32_t)h, 1};
	ii.mipLevels = 1;
	ii.arrayLayers = 1;
	ii.samples = VK_SAMPLE_COUNT_1_BIT;
	ii.tiling = VK_IMAGE_TILING_OPTIMAL;
	ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	VkImage img;
	CHECK(vkCreateImage(g.dev, &ii, nullptr, &img));
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(g.dev, img, &req);
	VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize = req.size;
	ai.memoryTypeIndex = g.mem(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkDeviceMemory mem;
	CHECK(vkAllocateMemory(g.dev, &ai, nullptr, &mem));
	vkBindImageMemory(g.dev, img, mem, 0);
	VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image = img;
	vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vi.format = ii.format;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	VkImageView view;
	CHECK(vkCreateImageView(g.dev, &vi, nullptr, &view));
	VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
	fi.renderPass = g.pass;
	fi.attachmentCount = 1;
	fi.pAttachments = &view;
	fi.width = (uint32_t)w;
	fi.height = (uint32_t)h;
	fi.layers = 1;
	VkFramebuffer fb;
	CHECK(vkCreateFramebuffer(g.dev, &fi, nullptr, &fb));
	VkBuffer rb;
	VkDeviceMemory rm;
	g.buffer((VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb, &rm);

	// The camera picture stand-in first, then the UI — the host's order.
	DrawList frame;
	frame.width = w;
	frame.height = h;
	frame.prims.push_back(make_image_prim(kSlotUser, 0, 0, (float)w, (float)h, bg_aspect));
	frame.prims.insert(frame.prims.end(), dl.prims.begin(), dl.prims.end());

	g.begin();
	r.prepare(g.cmd, 0, frame, ui);
	VkClearValue clear{};
	clear.color = {{0, 0, 0, 1}};
	VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	bi.renderPass = g.pass;
	bi.framebuffer = fb;
	bi.renderArea = {{0, 0}, {(uint32_t)w, (uint32_t)h}};
	bi.clearValueCount = 1;
	bi.pClearValues = &clear;
	vkCmdBeginRenderPass(g.cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
	r.draw(g.cmd, 0, {{0, 0}, {(uint32_t)w, (uint32_t)h}});
	vkCmdEndRenderPass(g.cmd);
	VkBufferImageCopy c{};
	c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	c.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
	vkCmdCopyImageToBuffer(g.cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &c);
	g.submit();

	Image out;
	out.w = w;
	out.h = h;
	out.px.resize((size_t)w * h * 4);
	void *p;
	vkMapMemory(g.dev, rm, 0, VK_WHOLE_SIZE, 0, &p);
	std::memcpy(out.px.data(), p, out.px.size());
	vkUnmapMemory(g.dev, rm);
	for (size_t i = 3; i < out.px.size(); i += 4) out.px[i] = 255;
	vkDestroyBuffer(g.dev, rb, nullptr);
	vkFreeMemory(g.dev, rm, nullptr);
	vkDestroyFramebuffer(g.dev, fb, nullptr);
	vkDestroyImageView(g.dev, view, nullptr);
	vkDestroyImage(g.dev, img, nullptr);
	vkFreeMemory(g.dev, mem, nullptr);
	return out;
}

// ─── Contact sheets (CPU) ──────────────────────────────────────────────────

struct Label {
	stbtt_fontinfo f{};
	std::vector<uint8_t> data;
	bool ok = false;
	explicit Label(const std::string &ttf)
	{
		FILE *fp = std::fopen(ttf.c_str(), "rb");
		if (!fp) return;
		std::fseek(fp, 0, SEEK_END);
		long n = std::ftell(fp);
		std::fseek(fp, 0, SEEK_SET);
		data.resize((size_t)n);
		ok = std::fread(data.data(), 1, (size_t)n, fp) == (size_t)n && stbtt_InitFont(&f, data.data(), 0);
		std::fclose(fp);
	}
	void draw(Image &img, int x, int y, const std::string &s, float px, uint8_t lum)
	{
		if (!ok) return;
		float sc = stbtt_ScaleForMappingEmToPixels(&f, px);
		int asc, desc, gap;
		stbtt_GetFontVMetrics(&f, &asc, &desc, &gap);
		float pen = (float)x;
		int base = y + (int)std::lround(asc * sc);
		for (unsigned char ch : s) {
			int g = stbtt_FindGlyphIndex(&f, ch);
			int x0, y0, x1, y1;
			stbtt_GetGlyphBitmapBox(&f, g, sc, sc, &x0, &y0, &x1, &y1);
			int gw = x1 - x0, gh = y1 - y0;
			if (gw > 0 && gh > 0) {
				std::vector<uint8_t> b((size_t)gw * gh);
				stbtt_MakeGlyphBitmap(&f, b.data(), gw, gh, gw, sc, sc, g);
				for (int yy = 0; yy < gh; yy++)
					for (int xx = 0; xx < gw; xx++) {
						int X = (int)pen + x0 + xx, Y = base + y0 + yy;
						if (X < 0 || Y < 0 || X >= img.w || Y >= img.h) continue;
						float a = b[(size_t)yy * gw + xx] / 255.0f;
						uint8_t *d = &img.px[((size_t)Y * img.w + X) * 4];
						for (int k = 0; k < 3; k++) d[k] = (uint8_t)(d[k] * (1 - a) + lum * a);
					}
			}
			int adv, lsb;
			stbtt_GetGlyphHMetrics(&f, g, &adv, &lsb);
			pen += adv * sc;
		}
	}
};

Image blank(int w, int h, uint8_t v)
{
	Image i;
	i.w = w;
	i.h = h;
	i.px.assign((size_t)w * h * 4, v);
	for (size_t k = 3; k < i.px.size(); k += 4) i.px[k] = 255;
	return i;
}

void blit(Image &dst, const Image &src, int x, int y, int scale_div = 1)
{
	for (int yy = 0; yy < src.h / scale_div; yy++)
		for (int xx = 0; xx < src.w / scale_div; xx++) {
			int X = x + xx, Y = y + yy;
			if (X < 0 || Y < 0 || X >= dst.w || Y >= dst.h) continue;
			if (scale_div == 1) {
				std::memcpy(&dst.px[((size_t)Y * dst.w + X) * 4], &src.px[((size_t)yy * src.w + xx) * 4], 4);
			} else {
				for (int k = 0; k < 4; k++) {
					int acc = 0;
					for (int j = 0; j < scale_div; j++)
						for (int i = 0; i < scale_div; i++)
							acc += src.px[(((size_t)yy * scale_div + j) * src.w + (size_t)xx * scale_div + i) * 4 + k];
					dst.px[((size_t)Y * dst.w + X) * 4 + k] = (uint8_t)(acc / (scale_div * scale_div));
				}
			}
		}
}

Image diff(const Image &a, const Image &b)
{
	Image d = blank(a.w, a.h, 0);
	for (size_t i = 0; i + 3 < d.px.size() && i + 3 < b.px.size(); i += 4)
		for (int k = 0; k < 3; k++) d.px[i + k] = (uint8_t)std::min(255, 4 * std::abs((int)a.px[i + k] - (int)b.px[i + k]));
	return d;
}

std::string size_tag(int w, int h) { return std::to_string(w) + "x" + std::to_string(h); }

}  // namespace

int main(int argc, char **argv)
{
	std::string repo = CAMUI_REPO;
	std::string out = repo + "/docs/ui/native";
	std::string only;
	bool want_diff = false;
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if (a == "--out" && i + 1 < argc)
			out = argv[++i];
		else if (a == "--only" && i + 1 < argc)
			only = argv[++i];
		else if (a == "--diff")
			want_diff = true;
		else {
			std::fprintf(stderr, "usage: uipreview [--out DIR] [--only SCENE] [--diff]\n");
			return 2;
		}
	}
	mkdir(out.c_str(), 0755);
	std::string ref = repo + "/docs/ui/ref";

	Gpu g;
	g.init();
	VkRenderer r;
	VkRenderer::Config cfg;
	cfg.physical_device = g.phys;
	cfg.device = g.dev;
	cfg.render_pass = g.pass;
	cfg.frames_in_flight = 1;
	if (!r.init(cfg)) {
		std::fprintf(stderr, "uipreview: renderer init failed\n");
		return 1;
	}
	Image thumb;
	load_png(ref + "/bg/thumb.png", &thumb);
	Gpu::Tex thumb_tex = g.texture(thumb);
	r.set_image(kSlotThumbnail, thumb_tex.view);

	struct Size {
		int w, h;
		float d;
		bool all;  // every scene, or the mock-up screens only
	};
	const Size sizes[] = {{1280, 800, 1, true},  {2560, 1600, 2, true}, {1280, 720, 1, false},
	                      {1024, 768, 1, false}, {1920, 1200, 1.5f, false}};

	std::vector<std::pair<std::string, Image>> natives;  // name_size -> image
	auto find_native = [&](const std::string &key) -> const Image * {
		for (auto &kv : natives)
			if (kv.first == key) return &kv.second;
		return nullptr;
	};

	for (const Scene &sc : scenes()) {
		if (!only.empty() && sc.name != only) continue;
		for (const Size &sz : sizes) {
			if (!sz.all && sc.mock.empty()) continue;
			Image bg;
			std::string bgp = ref + "/bg/" + sc.bg + (sz.d > 1 ? "@2x" : "") + ".png";
			if (!load_png(bgp, &bg)) {
				std::fprintf(stderr, "uipreview: missing %s (run docs/ui/ref/render_refs.py)\n", bgp.c_str());
				return 1;
			}
			Gpu::Tex bg_tex = g.texture(bg);
			r.set_image(kSlotUser, bg_tex.view);
			Ui ui;
			ui.set_viewport(sz.w, sz.h, sz.d);
			ui.settle();
			const DrawList &dl = ui.update(sc.state, 100.0);
			Image img = render(g, r, ui, dl, (float)bg.w / (float)bg.h);
			vkDeviceWaitIdle(g.dev);
			g.free_tex(bg_tex);
			std::string key = sc.name + "_" + size_tag(sz.w, sz.h);
			save_png(out + "/" + key + ".png", img);
			std::printf("wrote %s/%s.png (%zu prims)\n", out.c_str(), key.c_str(), dl.prims.size());
			natives.push_back({key, std::move(img)});
		}
	}

	// ── motion strip: state changes sampled at 0/60/120/180 ms (rail + top) ──
	if (only.empty()) {
		struct Change {
			const char *label, *from, *to;
		} changes[] = {{"record start", "VideoIdle", "Recording"},
		               {"pro panel open", "Main", "Pro"},
		               {"warning in", "Main", "DepthHint"}};
		const double ts[] = {0, 0.06, 0.12, 0.18};
		Image bg;
		load_png(ref + "/bg/Main.png", &bg);
		Gpu::Tex bg_tex = g.texture(bg);
		r.set_image(kSlotUser, bg_tex.view);
		Label lab(repo + "/third_party/inter/ui/Inter-600-14.ttf");
		Image strip = blank(16 + 4 * (640 + 16), 3 * (400 + 44) + 16, 24);
		for (int c = 0; c < 3; c++) {
			Ui ui;
			ui.set_viewport(1280, 800, 1);
			ui.settle();
			State a = find_scene(changes[c].from)->state, b = find_scene(changes[c].to)->state;
			b.reticle.serial = a.reticle.serial;  // the same tap: no re-pop
			ui.update(a, 0.0);
			for (int k = 0; k < 4; k++) {
				const DrawList &dl = ui.update(b, 1.0 + ts[k]);
				Image img = render(g, r, ui, dl, (float)bg.w / (float)bg.h);
				int x = 16 + k * (640 + 16), y = 8 + c * (400 + 44);
				char t[96];
				std::snprintf(t, sizeof t, "%s, t = %d ms", changes[c].label, (int)std::lround(ts[k] * 1000));
				lab.draw(strip, x, y + 10, t, 20, 230);
				blit(strip, img, x, y + 44, 2);
			}
		}
		vkDeviceWaitIdle(g.dev);
		g.free_tex(bg_tex);
		save_png(out + "/contact_motion.png", strip);
		std::printf("wrote %s/contact_motion.png\n", out.c_str());
	}

	// ── contact sheets ──
	Label label(repo + "/third_party/inter/ui/Inter-600-14.ttf");
	const int kHead = 44;
	// 1x: every mock-up screen, reference left, native right.
	{
		std::vector<std::string> mocks;
		for (const Scene &sc : scenes())
			if (!sc.mock.empty() && find_native(sc.name + "_1280x800")) mocks.push_back(sc.name);
		if (!mocks.empty()) {
			Image sheet = blank(2560 + 48, (int)mocks.size() * (800 + kHead) + 16, 24);
			int y = 8;
			for (const std::string &m : mocks) {
				Image refimg;
				load_png(ref + "/" + m + ".png", &refimg);
				label.draw(sheet, 16, y + 10, m + " - approved mock-up (Chrome)", 20, 230);
				label.draw(sheet, 16 + 1280 + 16, y + 10, m + " - native camui (Vulkan), 1280x800 @1", 20, 230);
				blit(sheet, refimg, 16, y + kHead);
				blit(sheet, *find_native(m + "_1280x800"), 16 + 1280 + 16, y + kHead);
				y += 800 + kHead;
				if (want_diff) save_png(out + "/diff_" + m + ".png", diff(refimg, *find_native(m + "_1280x800")));
			}
			save_png(out + "/contact_mockups_1x.png", sheet);
			std::printf("wrote %s/contact_mockups_1x.png\n", out.c_str());
		}
		// 2x: one sheet per screen (5120 wide), for the crispness check.
		for (const std::string &m : mocks) {
			const Image *nat = find_native(m + "_2560x1600");
			Image refimg;
			if (!nat || !load_png(ref + "/" + m + "@2x.png", &refimg)) continue;
			Image sheet = blank(5120 + 48, 1600 + 2 * kHead, 24);
			label.draw(sheet, 16, 16, m + " @2x - approved mock-up (Chrome, device scale 2)", 40, 230);
			label.draw(sheet, 16 + 2560 + 16, 16, m + " @2x - native camui, 2560x1600 @2", 40, 230);
			blit(sheet, refimg, 16, 2 * kHead);
			blit(sheet, *nat, 16 + 2560 + 16, 2 * kHead);
			save_png(out + "/contact_" + m + "_2x.png", sheet);
			std::printf("wrote %s/contact_%s_2x.png\n", out.c_str(), m.c_str());
		}
	}
	// States not drawn: native only, two per row.
	{
		std::vector<std::string> st;
		for (const Scene &sc : scenes())
			if (sc.mock.empty() && find_native(sc.name + "_1280x800")) st.push_back(sc.name);
		if (!st.empty()) {
			int rows = ((int)st.size() + 1) / 2;
			Image sheet = blank(2560 + 48, rows * (800 + kHead) + 16, 24);
			for (size_t i = 0; i < st.size(); i++) {
				int x = 16 + (int)(i % 2) * (1280 + 16), y = 8 + (int)(i / 2) * (800 + kHead);
				label.draw(sheet, x, y + 10, st[i] + " - native camui, 1280x800 @1 (no mock-up: docs/UI.md rules)", 20, 230);
				blit(sheet, *find_native(st[i] + "_1280x800"), x, y + kHead);
			}
			save_png(out + "/contact_states_1x.png", sheet);
			std::printf("wrote %s/contact_states_1x.png\n", out.c_str());
		}
	}
	// Other aspect ratios, shown at their own pixel size (1920x1200 halved).
	{
		const char *mocks[] = {"Main", "DepthHint", "Recording", "Pro", "Review"};
		const Size other[] = {{1280, 720, 1, false}, {1024, 768, 1, false}, {1920, 1200, 1.5f, false}};
		int width = 16 + 1280 + 16 + 1024 + 16 + 960 + 16;
		Image sheet = blank(width, 5 * (800 + kHead) + 16, 24);
		int y = 8;
		bool any = false;
		for (const char *m : mocks) {
			int x = 16;
			for (const Size &sz : other) {
				const Image *n = find_native(std::string(m) + "_" + size_tag(sz.w, sz.h));
				if (!n) continue;
				any = true;
				std::string t = std::string(m) + " " + size_tag(sz.w, sz.h) + (sz.d != 1 ? " @1.5 (shown at 1/2)" : " @1");
				label.draw(sheet, x, y + 10, t, 20, 230);
				int div = sz.d != 1 ? 2 : 1;
				blit(sheet, *n, x, y + kHead, div);
				x += n->w / div + 16;
			}
			y += 800 + kHead;
		}
		if (any) {
			save_png(out + "/contact_aspects.png", sheet);
			std::printf("wrote %s/contact_aspects.png\n", out.c_str());
		}
	}

	vkDeviceWaitIdle(g.dev);
	r.destroy();
	g.free_tex(thumb_tex);
	return 0;
}
