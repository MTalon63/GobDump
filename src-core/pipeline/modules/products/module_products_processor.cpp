#include "module_products_processor.h"
#include "imgui/imgui.h"
#include "logger.h"

#include "handlers/product/product_handler.h"
#include "products/dataset.h"
#include "products/product_process.h"

namespace satdump
{
    namespace pipeline
    {
        namespace products
        {
            ProductsProcessorModule::ProductsProcessorModule(std::string input_file, std::string output_file_hint, nlohmann::json parameters)
                : ProcessingModule(input_file, output_file_hint, parameters)
            {
                logger_sink = std::make_shared<widgets::LoggerSinkWidget>();
                // logger_sink->set_pattern("[%D - %T] %^(%L) %v%$");
                logger_sink->max_lines = 500;
            }

            std::vector<ModuleDataType> ProductsProcessorModule::getInputTypes() { return {DATA_FILE}; }

            std::vector<ModuleDataType> ProductsProcessorModule::getOutputTypes() { return {DATA_FILE}; }

            ProductsProcessorModule::~ProductsProcessorModule() {}

            void ProductsProcessorModule::process()
            {
                logger->add_sink(logger_sink);

                try
                {
#if 0 // TODOREWORK Make a process_dataset again?
        satdump::process_dataset(d_input_file);
#else
                satdump::products::DataSet dataset;
                dataset.load(d_input_file);

                std::string pro_dir = std::filesystem::path(d_input_file).parent_path().string();

                for (auto d : dataset.products_list)
                {
                    std::string pro_path = pro_dir + "/" + d;
                    logger->warn("Processing product at " + pro_path);

                    // Skip no-autogen products; image load costs ~197 MiB and is discarded.
                    {
                        auto meta = satdump::products::loadProduct(pro_path, false);
                        if (!satdump::handlers::has_autogen_preset_for(meta->instrument_name, d))
                        {
                            logger->debug("No autogen preset for " + meta->instrument_name + ", skipping image load");
                            continue;
                        }
                    }

                    auto prod = satdump::products::loadProduct(pro_path);
                    satdump::products::process_product_with_handler(prod, pro_dir, d);
                }
#endif
                }
                catch (...)
                {
                    logger->del_sink(logger_sink);
                    throw;
                }

                logger->del_sink(logger_sink);
            }

            void ProductsProcessorModule::drawUI(bool window)
            {
                ImGui::Begin("Products Processor", NULL, (window ? 0 : NOWINDOW_FLAGS) | ImGuiWindowFlags_NoScrollbar);
                logger_sink->draw();
                ImGui::End();
            }

            std::string ProductsProcessorModule::getID() { return "products_processor"; }

            std::shared_ptr<ProcessingModule> ProductsProcessorModule::getInstance(std::string input_file, std::string output_file_hint, nlohmann::json parameters)
            {
                return std::make_shared<ProductsProcessorModule>(input_file, output_file_hint, parameters);
            }
        } // namespace products
    } // namespace pipeline
} // namespace satdump