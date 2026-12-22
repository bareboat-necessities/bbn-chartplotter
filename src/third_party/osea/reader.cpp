#include "public.hpp"
#include <osea/hydro.hpp>

namespace osea {
namespace {
constexpr uint64_t modeledDepthLimit = 4ull << 20;
struct DepthRule {
  std::string_view id, datum;
  unsigned bands;
  std::string_view region{}, sha{}, raster{};
};
const DepthRule& depthRule(std::string_view id) {
  static constexpr DepthRule rules[]{
    {"RWS","",8},
    {"PANGAEA.972152","MSL",8},
    {"PANGAEA.972153","MSL",8},
    {"PANGAEA.898407","Normal Null, EGG97, geoid separation 40.17 m",8},
    // BEGIN generated bathymetry rules
    {"nied-nankaiTrough-2020","GtTM native (unspecified)",15,"japan","ef67ea90fcf8baea2a098db81e37515f75fcaea9c054c65e2a89b723fd1b72e3"},
    {"nied-eastJapan-2020","GtTM native (unspecified)",15,"japan","c7fc32f52d002eac159be5495cd54c2d0d835916dd591612a7bbb0579a7c8b25"},
    {"nied-japanSea-2020","GtTM native (unspecified)",15,"japan","7b06e3523a7c620e3ff89de344c83f7b4ee92df28542e55dcbbebb4578cfa3b9"},
    {"gttm-okinawa-2020","GtTM native (unspecified)",15,"japan","2c90051d102a5fde85c79c4780bf7c49260ec2fc5ca800e8ada684e86a9e050d"},
    {"gttm-nagasaki-2020","GtTM native (unspecified)",15,"japan","86fcf0d90e514a9644698e2bd6d3777b37c45b67c7c408acde5d3378b199759d"},
    {"gttm-koshikijima-2020","GtTM native (unspecified)",15,"japan","fc6f526baf5ce1629d274ddc0852bfd57ed3552b693a1d905432abe7dffcf875"},
    {"gttm-okinawa-north-2020","GtTM native (unspecified)",15,"japan","86a95a7c269f5506542f4b9697d5be2030140d58b4078a03cad6d8b5a3803002"},
    {"gttm-yaeyama-2020","GtTM native (unspecified)",15,"japan","730fc8a3119f25e820c06d02fbcc236f22ce9c040264cade860280588a5e8316"},
    {"gttm-miyako-2020","GtTM native (unspecified)",15,"japan","b8b3ffaebe69654bb77eaac69ca5e19273849436c177cc670b21c5ea83bc0c9a"},
    {"gttm-amami-2020","GtTM native (unspecified)",15,"japan","54c237529099d218e8285d2010598c7cce1fb77f171ab026da157e1e5039954f"},
    {"au-nsw-middle-harbour-2015","AHD",12,"australia","142dce526a30cc1b646af07775334725a9a320175d3ae05350af0aafd6cdcfef"},
    {"au-nsw-bouddi-hawkesbury-2015","AHD",12,"australia","e5740f61b89fd93313cba470761c902916f24af657c97d3ca948039de12996ff"},
    {"au-nsw-north-head-2014","AHD",12,"australia","6a2e8d82f9b14baf28d0bbc8beece10594ac800be85399b176cc6ccef22e5b25"},
    {"au-nsw-northern-beaches-south-2014","AHD",12,"australia","3fbed508c651b4dff7ca9c50b7de0e29955e631eb82c9df7c64d20c39f6eddcc"},
    {"au-nsw-northern-beaches-north-2014","AHD",12,"australia","cd2ac86a242a64e6edff2eaff43b2cfd4a076fe0e966c14c6fa4da9ccd205a55"},
    {"au-hobart-reference-site1-2023","MSL",8,"australia","bb85f43c2e4f5b3d62fb5f9d206883b60a92751a375173d1405b7e5fdf81fcc3","9c61ce4e2798d0406ad08f63bee2d0e5ae87ad25c3d2d0f3e7ea6509b3d713d7"},
    {"au-hobart-reference-site2-2023","MSL",8,"australia","bb85f43c2e4f5b3d62fb5f9d206883b60a92751a375173d1405b7e5fdf81fcc3","886103f23cbcf777a2ac60b5c4f3a4c18d249628edac5e1bdc584f694a7ea8fd"},
    {"au-aho-reference-rottnest-site1-2023","MSL",8,"australia","7df43a828c1d5af8fe9c54b7df2fcd3b33f036229aa36002d75f10d5a681f8a4","fca4d88fc46956475f88a0a86774758ab607025bae4710926d051c2ef5eb5bea"},
    {"au-gulf-st-vincent-north-2020","MSL",12,"australia","7f26125b1613ee997a2e8a49d4719e7954c5b932334d65a148bba0256eee32eb","965276c73f1148b83fa43b5f57c3cdadcddfe4d29e5a4b50a8dbbf8ca147c4d4"},
    {"au-moreton-approaches-2023","MSL",12,"australia","abfe28b67b0b41c4c447d43a276e2a191940d878adef6add2ec7f2c8f55ba5a2","4ea894ef58255a80d4cd2146bde4a21ca8b97c3f1a010a6b274692d1402c23f9"},
    {"au-hipp-backstairs-passage-2021","MSL",12,"australia","d4d66bac0906b30491883e09600ff6b5f940c3488b6a7964aba46327c6513b1f","6c8fbe2cf95ea7c3f86efdf776643dcabc1a069b510517e18b817aa94bd1f9bd"},
    {"au-hipp-bass-pyramid-2023","MSL",12,"australia","7e101cb1b9fe9b98c000160563f4261175bf02fc5c7f55c4767cfeb0e9c55845","04e60a04d3a334159ec03376253aa96ab97fd9742f3fe34124a665b8054de264"},
    {"au-hipp-broome-west-2024","MSL",12,"australia","5db75ec65aba178ec7ed43f4a10dee7848358df57e6711c7895b6ed44a811e29","b541caf893324b48486a3f0dd23541a770cfa777ad292961eceb01649550c792"},
    {"au-hipp-cape-barren-babel-2021","MSL",12,"australia","823a8dd969739409ab307fe7f271dddac6800bc903eab26d5b8617812315ca6c","7e4427bb87a12e73b77b953733d74cebfed3db5777a050117090f5b5f81f62e5"},
    {"au-hipp-cape-leeuwin-2022","MSL",12,"australia","8d22a8676256a7a16168ccbdeb0c4ff800a3d71a9b37162a9cd1e38611536f26","7391659ca37b6ededed5d964d733ee69ff69a54bc7e4473e746278e264625a11"},
    {"au-hipp-kangaroo-island-se-2023","MSL",12,"australia","5b2674cc471da08b6a274e2408af843d429039f7e2c983fc19419b836ccc803e","b86fd5dfcf87eb3b9847f979a11b66aea6632c55238524c4253ee74a480ce8dd"},
    {"au-hipp-torres-strait-west-2020","MSL",12,"australia","d3c3574cb7987aadf235d6b901ed41034836d98962b2fe88b8380fade7910a2d","22fe9f410e00ea11602a765486a5080328a0465c2c68ce37ec40fb1693fcac1e"},
    {"au-port-phillip-tielines-2021-sandringham","EGM2008",12,"australia","8c8cc5c3f6874eea23f2009d828030012681b5d7c96027a5102054b8af034018","09a02c72beda1cd14f837791e5d3ff740ee3ae36cae57d54c1820ee17ce02dad"},
    {"au-port-phillip-tielines-2021-st-leonards","EGM2008",12,"australia","8c8cc5c3f6874eea23f2009d828030012681b5d7c96027a5102054b8af034018","8c29a136d995f9f5126ecfa8d0f2ac3b8a91457935fe9a15dfd6b7938275c380"},
    {"au-cockburn-sound-2004","EGM2008",12,"australia","82131b86721c1b83c8e4f4ee119024b037706246d3ebe505d398a5e73fcbde09","b357917e383c808f63c951de21ed2d75b374b4b18910cd3548b564f31b889fb0"},
    {"au-port-phillip-drift-algae-2018","EGM2008",12,"australia","3883dfa4d5eaf7bccab2deae8e21e2566def0bc25105bded9dec86d234a252b6","35411365b8d1dc1224aad9f2982f1e9e130edd3a1a741f33d70ef9d6c121cf74"},
    {"au-portsea-hole-2018","EGM2008",12,"australia","a651f8723054873f4efbaa6938e614bc27f7af53e05fc9ce0e5464400e157e60","244d4f5f1590f8c8b13a151f44dc8e1e5abc238d5973682663625f5dbd8fb139"},
    {"au-rottnest-2010-si50","EGM2008",12,"australia","230b8a946ff94952b55e495b98cc7f3fbfbc6efe79c5c61a3faac2aa40a96cb2","f9adff85dd76b186e7f08b93427583f934ae2a2b5cb6592e5409d2f6101c33d2"},
    {"au-rottnest-2010-sj50","EGM2008",12,"australia","230b8a946ff94952b55e495b98cc7f3fbfbc6efe79c5c61a3faac2aa40a96cb2","8639f412a772e61ee6cf7bd37fcb7a5c80984b9af94f167209c20950bc27db2c"},
    {"au-sydney-harbour-2004","EGM2008",12,"australia","1fae1314cfdecc1e32c5cb0e1c79346773b6b62f234f01166f4ba7af6e14760b","17baa4320bd960b220bbfb1884796fbfe2185446cfe0d1d6df193abbead9fca8"},
    {"au-victoria-nearshore-2008-2009","Unverified source vertical reference",12,"australia","5b842d8e2c2b92cf3a310cb74cb09204f2eb85639a93b00ae0bd3170f6f67ffb"},
    {"au-peterborough-port-fairy-2018","MSL",12,"australia","4bcd6202414f446adc81c0e5483aba0d03385a0b760da83cba5578403af11015","9d979ec5b0a8c25a81611c782de02f5c5d36d374607d93451fccd0a35bcf651d"},
    {"au-darwin-harbour-2010-2011","MSL",12,"australia","9955a3726befd7c49321625ecea3d1786065850c5157949393ac5670e2e7e614","42e0a8c7dcb000866414f1e6b879ab70c40f3cb11e26bd175050393d17452d93"},
    {"au-sydney-harbour-1997","EGM2008",12,"australia","7208659232edf763c6cf5598ad8b1f1dcc809a60ff793c442be52ba802bcd6ab","1e26482962dd6accad7d496f3738c7fb5f68bd6afe56031b01d10899e99ed297"},
    {"au-raine-island-2021-32754-01","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","159380b602407bde0bb53e61919eb3b79640a68eadfb8cd3107df5714b7e82c5"},
    {"au-raine-island-2021-32753-01","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","20ab636777f4ca3746b4173d7eba5dc0d934f584f0bd82288b1d37bae01cd05a"},
    {"au-raine-island-2021-32752-01","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","4807e791043c8baa2b05b60d3d7e80df10726e533d22730676be621f0d2760dd"},
    {"au-raine-island-2021-32755-01","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","f02115e2ae960eb189612493f651fd46efd610bb95aefc653f365175f325f42b"},
    {"au-raine-island-2021-32755-04","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","bdb5329046347a86a01f382de49de89c196d232139a686858294e0e7c5c21b0e"},
    {"au-raine-island-2021-32756-01","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","4fc7d3957eb3658fa7b314c6684ea37126db795e2093a54c81d25270421002f5"},
    {"au-raine-island-2021-32756-04","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","5cd973bb77ccfb2c456999a39bab3dc2ed506fa3b453cb1643dee4b5ee79f5bc"},
    {"au-raine-island-2021-32755-05","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","09ca3cc39657f2746cc5841b81548554a5de8e271809581bd13cbaa9b51a171b"},
    {"au-raine-island-2021-32755-02","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","01520f462a076843a54936ea0c43487018db43f1cc38cae0fd084065d1c2cc53"},
    {"au-raine-island-2021-32756-03","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","e8c38f840b364c9c690fcb0ba9433f346bfe75a03d0285fc77a3636ca5ad4c17"},
    {"au-gbr-northern-depths-2020","MSL",15,"australia","99b2886ddacc92cd9581384b62690da103c76b3e8121196390a40fc3ca81b7ca","75414c6c0052f0a3f0610783d5dbb74768ba129d33054984ac0f6b079801750d"},
    {"au-raine-island-2021-32755-03","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","1c38c4a012701f2eb84c0dfb6a405241b0d056da12c789f703dcf2911509e9c1"},
    {"au-raine-island-2021-32756-02","EGM2008",15,"australia","0be380c5f01939bdae7a365d7aeca5d098b3e9cff00a33f21889c6f3bc3dd724","525298a7df3aa116deeb0b93b03ca035181a913a4da2d90bbc0ba8a95c41c577"},
    {"au-carnarvon-shelf-2008-cloates","MSL (WXTide32 tide correction)",12,"australia","2c75c0f435bd6ce1413a8bf6f6a613355c328c117410cca7bfe0cd45792f8510","39be9a7a9bccc90aa515e85930adcaa46a0f412e54e16c914e73c3e0e778123d"},
    {"au-carnarvon-shelf-2008-far-north","MSL (WXTide32 tide correction)",12,"australia","2c75c0f435bd6ce1413a8bf6f6a613355c328c117410cca7bfe0cd45792f8510","ef4a3a60c73c319764d17ff5301d30179aff3713c8db03d448e4aa4bf27dd67b"},
    {"au-carnarvon-shelf-2008-north-1","MSL (WXTide32 tide correction)",12,"australia","2c75c0f435bd6ce1413a8bf6f6a613355c328c117410cca7bfe0cd45792f8510","29d190bbc8f13c2c57fc45d8faabbc9787da677dcc6b38a8d88b340b8b36f879"},
    {"au-carnarvon-shelf-2008-north-2","MSL (WXTide32 tide correction)",12,"australia","2c75c0f435bd6ce1413a8bf6f6a613355c328c117410cca7bfe0cd45792f8510","dd72e5f4480f20b6837de69f8e9df9791996b4be01c79ea9fd1180198988a9dc"},
    {"au-carnarvon-shelf-2008-north-3","MSL (WXTide32 tide correction)",12,"australia","2c75c0f435bd6ce1413a8bf6f6a613355c328c117410cca7bfe0cd45792f8510","5a3731aa5ff9074598a34324705705dae026352197afe3a378686637caee0f39"},
    {"au-carnarvon-shelf-2008-south","MSL (WXTide32 tide correction)",12,"australia","2c75c0f435bd6ce1413a8bf6f6a613355c328c117410cca7bfe0cd45792f8510","5c12254f76b87b3f3b1b6d79f882d635fb1c3aec6ba568ade64cbba74ba5b36a"},
    {"au-shark-bay-sdb-2021","EGM2008",12,"australia","b7237d1af52158d8585de4e7f0ad956f8841c08e72aad1201c39d95ff1434a5f","7af418a72ca2eea741a465c33de1f64aa6fb47f343ec908fcfa9bfdbc0a51e72"},
    {"au-csiro-estuary-brisbane-moreton-2025","AVWS (EPSG:9458)",12,"australia","5a1f4d9d1357bf324045524fce6394752405ac91cde41bf815e8e96179c3c3c2","f76517bf4ddb0f671cf0f8901f0cd1b33788b6f70ec1fcd735cab3684825dd02"},
    {"au-csiro-estuary-gold-coast-2025","AVWS (EPSG:9458)",12,"australia","b9bad821c361ddb672a95b3e961ca4213ceffdc53d02ae5d3ecb563bcfee65d1","dbc3244877bb2f534811adf6f57ac44d04f35dc4b8661f70c21bc2239deed1d0"},
    {"au-csiro-estuary-whitsundays-2025","AVWS (EPSG:9458)",12,"australia","c161764fd04dc11be666ecbd4fb6225560db70ba5ceff06bfd83d711def9c13c","020c73adfe9c290510840b0c399964c34412d215e95f8ae0cbe8ac04a97ea808"},
    {"au-csiro-estuary-mackay-2025","AVWS (EPSG:9458)",12,"australia","6d91c47a6b5973bae3fcb2688f8c9c99d6cc1e73ff5de276677a742c4e5d6632","a5eaad66ea9f9f020d8dd59e43f67b8782250e8977f933bd0dc6f4dcd7b4eb64"},
    {"au-csiro-estuary-townsville-2025","AVWS (EPSG:9458)",12,"australia","bcfd84bc2eb425355e18c459cd73309bb94d1599f6503fa15846bbc1cfacda5e","00eafaec85f3d38c9978a4dc3ee32e2166ea8d937b73d2d391f2c9b9802eb9fd"},
    {"au-csiro-estuary-cairns-2025","AVWS (EPSG:9458)",12,"australia","54eadaacb9a28651e91a8ae4b57b8f897f15aa38a1156f54c7155d4c1f1da837","834f2cf448edecd96806e6da1bfbe69ac890303ece11d2e38f28d400ec317d41"},
    {"ga-perth-2026","MSL",14,"australia","a8d2b62d9d530042c00d7520e09e57defe6109d00300fa34cf6dbcc40843aeb9","a4e448f5305a770fb5cddf2538810f85ad7e80f9a5a1a3698d1e4887c4bed79f"},
    {"ga-australia-2026","MSL",15,"australia","4f1409ce9edcd451a850611791c300eeb383d905ce48fa1823a9b8ca5e6ddec6","105e3fa5db779f3d37f37451305fc66ba2bcf491918f07f3875bd9efe304baea"},
    {"gttm-yonaguni-2020","GtTM native (unspecified)",15,"japan","3a5df463982d6158d4e962ed873b67b3ef525fff114d079093ba425969e6bc49"},
    {"gttm-okinoerabu-2020","GtTM native (unspecified)",15,"japan","ba251ae3738f864d33d713326121c00645a6e386a24b02707ec32d3f2669913a"},
    {"gttm-tokara-2020","GtTM native (unspecified)",15,"japan","58572744c25592425fb157aade1b7ecc51c82fcdd170f72235d30ab1255369e7"},
    {"gttm-daito-2020","GtTM native (unspecified)",15,"japan","6d29bf51b5eb1441f81f74fe34b6911b570319a44bff2e8c5b1421ed9d5e59aa"},
    {"gttm-ogasawara-2020","GtTM native (unspecified)",15,"japan","f31fa786a2a5d8fe9fee9dccebfb961684d48bef40ebae8ce83168ec6b3b8738"},
    {"gttm-hokkaido-north-2020","GtTM native (unspecified)",15,"japan","61a42ae0cac20a3da579add55beeeef318d0a52b0ee2fd746c5dfd2725a4fa32"},
    {"gttm-iwo-2020","GtTM native (unspecified)",15,"japan","fe49fe7eabbbbb1d010abd0bd5647acda3a5340b5417ad8581664c62e0488c80"},
    {"gttm-minamitorishima-2020","GtTM native (unspecified)",15,"japan","bdde60c07cbdfdf00e0fd1f89fcf4a5fdae8f448cfb381a463b8c7b8aa1c5ad0"},
    {"gebco-2026-japan","MSL",7,"japan","0806f3c91426fc9f8cf4ae73bd64511f02f4964c494aa3160a8101ff99e4cc8a"},
    {"gebco-2026-australia","MSL",7,"australia","145618156590f79021fb179084c5f03a958cf09ee3e5843dc30977ea87b8e7d2"},
    {"de-emodnet-hr-kiel","LAT",12,"europe","43592595b4e91c290edb67cb68b4674a246337872da0e7b0b5ce2781c2e2e886","6df6a08b664a5751f8e13609c0dca8c651b10c52bedabd8d71b1e03aabe4811e"},
    {"it-emodnet-hr-venice","LAT",12,"europe","ee1e4eb8dc182e6ed1b3eb25ab0b687a762a689c96e01dc9e76af8ea32540782","02953d752b4bf40d88cec3ee1b0fe6023d2e1c5b412ee7c5eeb8f77c1a689c78"},
    {"gr-emodnet-hr-corinth","LAT",12,"europe","5808b629ca900fbf6513cb4dc69d6796150fcfe7d761bcfeb180ef487b7d10b3","828174e59dac68b5b7be557254a65e8632c407ae64b3ed5040a2440d0ea309b3"},
    {"fr-shom-ile-de-re","MSL (niveau moyen)",12,"europe","fde5d826c8a5fa257b6d0392b2d1f51d8cdba801924187625c0316e3ab29f5df","02152b63cbc427ee400b321dfa38e7081ccf6a60ee5d361ea27ae6198a6201c5"},
    {"fr-shom-saint-malo","MSL (niveau moyen)",12,"europe","c4571c4b97fbcc6fd0ea1e2e43bf59b49903550f7c8b83f64691677542dc9952","df57c296a7de6604192871c7763bff1cdac4949847175a261be212b898742134"},
    {"fr-shom-boulogne","MSL (niveau moyen)",12,"europe","71beadb64a2e4889beaa2abc0bbbd0bc99c0dd8e5a47d66670e923a15f3bc8a0","fd46f10a53f2608be7922554fa3a3d6143dd9a9d5329e87ea253c08bba4e190f"},
    {"fr-shom-arcachon","MSL (niveau moyen)",12,"europe","ef6921ad6f77ca2beb94a2b314c32bcd6fa474e339349ee1d2cf279bfbca469e","94d1a1ecbbdd94458cd6ff246fccd12d2be0d14272b04651d1d0f9117d168e1a"},
    {"fr-shom-gironde-downstream","MSL (niveau moyen)",12,"europe","1b5ea7dfbbebc0e0e5928e526814743a4fe9b25721fdeab850d60b726a2a725f","726ceb9fa9da8bcae3aefb402b5f890aabc32eaca2b82089b71eba91d8ae539f"},
    {"fr-shom-gironde-upstream","MSL (niveau moyen)",12,"europe","bf394199dc77d67fc37c67cf7442f228c4e13a8edff79f7f7af1b45bd33c9b48","5c3b4b2481beee8162dd8628a6be3a9b508f4edee1bd5bacb37398cf3deabe86"},
    {"fr-shom-golfe-normand-breton","MSL (niveau moyen)",12,"europe","a8ddc5ff607148ee29dc37baf9818eb345535d7eb32558f7071afc476ce5e970","c778ddb5fed5f4c5634f516a88377bfdbf631bc018aa8f82e714309a6f4eb959"},
    {"fr-shom-morbihan","MSL (niveau moyen)",12,"europe","c37b5ddb09fa2a5f201e6d20b25323ee90b8e313e1c6ff67916e4114152df0ce","b6eddd7486ee4b2e343d280646ee3a50b46025a78f6f949a51fd24445e3df7f1"},
    {"fr-shom-pas-de-calais","MSL (niveau moyen)",12,"europe","f8bd0b6d7d9d5feb7b868d26111f68a59e0b29664ee3bf8ffa0f2229eec0355f","bf22bb369a39091a90930351301b3d2f865c10c516f20271a1e87354901ab5c7"},
    {"fr-shom-pertuis-charentais","MSL (niveau moyen)",12,"europe","1c7e52dbd6e922ee88a4b567ff962546b387f558de3869ca10423bec9cf08e1d","83b685ec6ce775cd9afb39724bd6c88150fd47d35969b66f9fa63b2889147c82"},
    {"ie-infomar-10-bantry","LAT (EPSG:5861)",12,"europe","12bed76bc5f62937f9b1ca75d2d8ff51101f569ecc84a35b2bf6d615a035fecd"},
    {"ie-infomar-10-cork","LAT (EPSG:5861)",12,"europe","a0cac867948954cc757a5ca26c9bf3ea363eed0469b56e59856de26a85ed3ff1"},
    {"ie-infomar-10-dingle","LAT (EPSG:5861)",12,"europe","b3eb7f0322340ddf19d20640e27cdc2eb13799096ed7857cbef6bc5f39224030"},
    {"ie-infomar-10-donegal","LAT (EPSG:5861)",12,"europe","713539edab77351db7fa9e9b5ba3de081e85b65b8782a015bce96c4ac0ac98ef"},
    {"ie-infomar-10-dublin","LAT (EPSG:5861)",12,"europe","750e81170cb3057b5e0fa8cea55ca16ab8fc011d945180f6ea56597a36b818db"},
    {"ie-infomar-10-galway","LAT (EPSG:5861)",12,"europe","6530019f37b7dd876dd3fb8161217ed55cdbd57d9deba6be4a968198ecc75fad"},
    {"ie-infomar-10-howth-drogheda","LAT (EPSG:5861)",12,"europe","8b115f5f1c139cd601e5e66078d49c080fb234e44a39a8e07067ad200ce53439"},
    {"ie-infomar-10-killary-clew","LAT (EPSG:5861)",12,"europe","921faef5bd9402bfa679892609ba6c90c73bd7f678ad16e0583c4121b1685db2"},
    {"ie-infomar-10-shannon","LAT (EPSG:5861)",12,"europe","12b2875deb5fbcf47ca29c9d0ba710e955c4f424104f8dffc9f323f1fec46257"},
    {"ie-infomar-10-waterford","LAT (EPSG:5861)",12,"europe","67ec71af7d788752db72280207e123de8fed1f093f9cf229e0116d4cf4b6e677"},
    {"ie-infomar-10-wexford","LAT (EPSG:5861)",12,"europe","de0a3d26cfb6a6cac5a187ddd0640585d8b61344410dadc3e6ab87f6636ee812"},
    {"ie-infomar-25-donegal","LAT (EPSG:5861)",14,"europe","1ffea0895737f40025f634cc3af384e0683f479334daa9d64c34fb21b1522fd8"},
    {"ie-infomar-25-east-mid","LAT (EPSG:5861)",14,"europe","903dd8cc332df4818cb5afc6baf05128a3cdabf7b1f1473db56540b73e9e18ac"},
    {"ie-infomar-25-east-north","LAT (EPSG:5861)",14,"europe","6368383848a98c76496fd9fea3e07a75adbf9caedacfb441491f55feec1d2323"},
    {"ie-infomar-25-east-south","LAT (EPSG:5861)",14,"europe","13870cd50c898c8b4aa9354491cf2a875af8b7e428a4762dbe27cc8c4a670b1f"},
    {"ie-infomar-25-north","LAT (EPSG:5861)",14,"europe","a28d5e91d13a4b3c890c87105e09ccc060a3ae5f530ba8f7f330b09668da2c75"},
    {"ie-infomar-25-north-west","LAT (EPSG:5861)",14,"europe","b1659e180fd367e2c3b6c1fa891ef26de2fd8188936c77babf1c16d6d2a012af"},
    {"ie-infomar-25-shannon","LAT (EPSG:5861)",14,"europe","78831d88061d8e7d8a0a489310d8600c4d59ae385136a77d2b92a95655013487"},
    {"ie-infomar-25-south-east","LAT (EPSG:5861)",14,"europe","e544775799c9f9bf2c5d760327b2b1f6dc54964b45f3162ac3574af9fb6a4642"},
    {"ie-infomar-25-south-west","LAT (EPSG:5861)",14,"europe","b1892ebbc70384a7ce34ecbef2978a526f21654f3f41aafed1e450ab3224dfdd"},
    {"ie-infomar-25-west-mid","LAT (EPSG:5861)",14,"europe","f4efb630f7d41b19c29f696424224fa9b58a5132376b739147b505257b2e96c5"},
    {"ie-infomar-25-west-south","LAT (EPSG:5861)",14,"europe","ef02e6e253118236a29b00bae03c8931a115d2190fddb33c844506ca03c22373"},
    {"gebco-2026-europe","MSL",7,"europe","c3de9541b6bf50f63866636c6b7204557e5ce079cbef815b8f2b8593c0c2b3bf"},
    {"no-bergen","Kartverket native, unverified",14,"europe","367878538f7567fd0bfeab37a43cea20cdb260ade4c2a1ee2ffd87429dbd0068"},
    {"no-geiranger","Kartverket native, unverified",14,"europe","08aff267099e9fd75f51f3474d7707640712676876d4c52edea4d9a3b35aff28"},
    {"no-kristiansand","Kartverket native, unverified",14,"europe","bad6ab7d2f19d112dc18fbeabb28f687808c554bf1a10a3e4c5980bae731a89f"},
    {"no-lofoten","Kartverket native, unverified",14,"europe","636f493c4f3ea658a961dbb08f05ff097a0331b087b6fb81e632b11322339046"},
    {"no-oslo","Kartverket native, unverified",14,"europe","ef5249cdc12369d0338da2643d380ba6145861faf0b2f97f2ee2ad78aedc5893"},
    {"no-sognefjord","Kartverket native, unverified",14,"europe","b75ddb6a7daaac2542334ac2b1b84aeaa74a97c93eaba85d085c2b973ea93073"},
    {"no-stavanger","Kartverket native, unverified",14,"europe","de50cc04a6ee2abfcc719e465a86cfb60de2d86b34c3e6f72c3ea741aabf21de"},
    {"no-tromso","Kartverket native, unverified",14,"europe","c420b733d4767019beff0037f7316f780010c2d14b94daf2187325057943b806"},
    {"no-trondheim","Kartverket native, unverified",14,"europe","c062549068184f24cfeb7190e02ff534773b4445568242d1ef77f153dbd6e7b8"},
    {"no-bodo","Kartverket native, unverified",14,"europe","3939b6049551f92d4e0a183e37678136aa4005b8ec2170642b3d6771f6b9794e"},
    {"no-harstad","Kartverket native, unverified",14,"europe","67a5b92e2c6381c99b2fd9824908904aef429d8456fd8e3025d1292ab2131326"},
    {"de-fehmarn-l13","Unverified survey reference",12,"europe","501da3107497b1394369372fb39fc58fcf9be597cd80c63900eb7db8a29e1bde"},
    {"es-socib-cala-millor","Geoid height, local reference",12,"europe","4bc276705f0adf57feeaa6490936b1cf7ec4c258ea27e69bb3ba0042b084763d"},
    {"es-socib-muro","Geoid height, local reference",12,"europe","9791cbcaefdcb150f38e36d6c545e0918eb8c869f4ece59b315f4eeecd288748"},
    {"es-socib-son-bou","Geoid height, local reference",12,"europe","2d70c09477d83eea5b18e5523a2d96badf9d212be094d238e16c0bf6b9797769"},
    {"de-baw-trave-2023","DHHN92 (EPSG:5783)",12,"europe","fca770bb5c06a739c912268c5acbb1ecef5a7b9ab628976f7d0da4aa7d7eb169"},
    {"de-bsh-baltic-10m","BSH native (unverified)",12,"europe","2ada8caee521594f37f4e4178234f177329cc5534954132f3142c03a449347ff"},
    {"trilawatt-dk-2020","DHHN2016 (EPSG:7837)",12,"europe","3970846fbc1c40b24fce5b9fd1577ac6bef992fc03ba6a8b5db0ecd45709eb4b","fd19f4e4530597550726b9dfb6986f626702b647129ad0969972171620401b91"},
    {"trilawatt-nl-2021","DHHN2016 (EPSG:7837)",12,"europe","b6b14d2f578ca18bba5c6fe66b2c024daa769b5ed0f88cd6169a0a4e836e8829","6cf5dc16a8cc740a1395e98bdedb54e374b25f0a3be25c344d3ad8052a8dd348"},
    {"trilawatt-de-2021","DHHN2016 (EPSG:7837)",12,"europe","e7c280f2bcad510855fba74d822fd88ef378f2326561f1ade3c300880cc2b50d","347fb842cb9666911c03398336f4c9566fcf45cde82767da981394bab939f00a"},
    {"de-bsh-north-50m","DHHN2016 (EPSG:7837)",14,"europe","c3d95ffcb30d100e0ea74f50bf2f58b7336a17dd5f0790b6f6156011ff79544b","56709b04af21c03983d55786b7a153a4fbdd29203541053b0af8e299ab1c132e"},
    {"de-bsh-baltic-50m","DHHN2016 (EPSG:7837)",14,"europe","c3d95ffcb30d100e0ea74f50bf2f58b7336a17dd5f0790b6f6156011ff79544b","13ae4ec0cc3907c86d44327c7cc68e6df5be81331bc7dc83065e1ca4752f188e"},
    {"emodnet-stockholm","LAT",14,"europe","614342a38976d9c5b558d5843fd9141d2c406947295d46f5c7b3c5b6e13f6b36"},
    {"emodnet-finland","LAT",14,"europe","c9f51e7ab4cc8e88b066dddbe8ddfa5fd028026f1e4ae39708dd86afff66410a"},
    {"emodnet-denmark","LAT",14,"europe","6106ffd15e88e6b318aee836dbc90b0902067f0b41dee85c3d5e6052d7173718"},
    {"emodnet-german-baltic","LAT",14,"europe","67d02aee8a9b5d4769ad0b556043e7b7e7baa3cc6a857e26c70953413da63810"},
    {"emodnet-gdansk","LAT",14,"europe","4f322a9f208005b4f87084930b5b8a4c9fce025b316508f5b3125563891326e7"},
    {"emodnet-catalonia","LAT",14,"europe","e23309d553fe506b46f2807cf22baa066a4d2daff4b7bcc22968405b034f5be4"},
    {"emodnet-riviera","LAT",14,"europe","233cb2cfa58a3edb3cac963a7356c6146d528fddcede862de0ada7edf1ecf5a7"},
    {"emodnet-adriatic","LAT",14,"europe","0803e00baee0b2e854fbb1deef2e5996a769cc775ebcb34a7bf62af090e1c2b5"},
    {"emodnet-dalmatia","LAT",14,"europe","7ce05e055cf16eaf480c264872febd2a316f1f165ec5a1305984ff99bf2a3347"},
    {"emodnet-aegean","LAT",14,"europe","ea89369c46d3f44bac2afb70987f0263d5ee7da7d1f46be7f0ca88297d0eb7ce"},
    {"emodnet-corsica","LAT",14,"europe","c33dd436c8033f1e537234de3a2bf99eb65b926a5d2598928f905ed7bff533e8"},
    {"emodnet-ionian","LAT",14,"europe","5a131fcb00d9d1db0c954cd2c39718a47c2c132b96a3a3f73a74562c6cda479e"},
    {"emodnet-balearic","LAT",14,"europe","553654d68e1691ef62cd56672a55c3c2c1fc8cb082c50e7400a143a99bb1f61a"},
    {"fi-syke","Local lake reference, unverified",8,"europe","6a7d273ea0d4ebca732cd43abbc0f350b07c4608a36ee2c8be416cdbe1f0a1cd"},
    {"nl-rws-wnn-n-nap","NAP",12,"europe","8c382bbcd00c92524ccf672921b0f25828388b8e81815fb3bece14d0789bf527"},
    {"nl-rws-zd-zeetoegangsgeul-ijmuiden-lat","LAT",12,"europe","6a176dcbafbbed7da1b96373be41a5d564c2bb72b94df75ae88c6d1662cfc8f7"},
    {"nl-rws-zd-zuid-nap","NAP",12,"europe","893222dd5051262c1fb34fb8817e6d38dc052f122b39bc19c5e0c009440c4089"},
    {"nl-rws-nn-waddenzee-nap","NAP",12,"europe","f3ec518de5bf403856900be0f36815c0b1d7f3490e2a1719ac465b97942c87bb"},
    {"nl-rws-zd-zeetoegangsgeul-rotterdam-lat","LAT",12,"europe","df220cb5cc3ef6a60346739d30bd45c15a39851cfe79447f5d351acb17185e1d"},
    {"au-imas-adelaide-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","cab643c2fbc8553a048c585f17bb649d3532f6b85243dfbb3b2afa338040f85d"},
    {"au-imas-adelaide-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","90ff492a24ed8fdd04d66b8e5485184afd906863b722473fd55ee9416a2135fc"},
    {"au-imas-broome-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","17271b509a2034802578bbc79db563df021a7673c308541bb0ba910c39678be3"},
    {"au-imas-cairns-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","282d3ee9c6484de8c29a4d100c7707f15555ce39b5b182aebaa6cf2e5e99e368"},
    {"au-imas-cairns-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","72b9628c4386c37ae8313e75229875e3553f0005903b3cc96780d34acff12d75"},
    {"au-imas-darwin-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","48fb78321d651f9cea6c5dedb51d8a240b147c78ff55bd8b2b83da4b3633ebf7"},
    {"au-imas-darwin-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","a899c2ada39549989b44a7c917405de61eaf4e4aaa2e5175101bb45c3d969388"},
    {"au-imas-fremantle-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","de288ab382e3668550cd3030a9a29878a3d8ed999f81a5a1a611d1961289263f"},
    {"au-imas-gold-coast-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","c563aeb51e43177bae1a804a62a3e7b6ced4a00f7ea8dfd58c33060382326ceb"},
    {"au-imas-hobart-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","4f9d935f36ac07c15ee31955e01af38e842353f1e5e5299dcecb0a6eb69b9ad1"},
    {"au-imas-hobart-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","117a3b10dac9e363bbaaf0dd39cdb097b0d8c96059831a423c12c831bfcba2c2"},
    {"au-imas-moreton-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","16de05138a027e6d736348052054faf8c42a6cb15a593ebce0f377f9d2ff02c2"},
    {"au-imas-moreton-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","fce2b11da60a511e30f3e6050e8b471caf28214615eb55d2e38a624d73c58345"},
    {"au-imas-ningaloo-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","eec668a5cfc72fb283a2ddb463193ca4158236acac7a4e531685a30f6876f211"},
    {"au-imas-ningaloo-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","01725a2a2f1af401f795f6ad6e0290a4307457e10b6bbd34368f43ca70de8fb1"},
    {"au-imas-pittwater-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","a57add6e1c5b8b1ada5201307f18a1e0e681c6f65a613a55dee8317d861ce357"},
    {"au-imas-pittwater-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","84e67a441630739c2ab6eafb579d532896c25b086b7d172cd551941081506165"},
    {"au-imas-port-phillip-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","58b7cd7c6384cffb35aa1c82fce4a51cc20d6a5f5e49737dd65bec727e5418ca"},
    {"au-imas-sydney-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","0d799f796af024b60eacbfaff4b5efa34a7a3c36fbf7671596eadc1dc60f989f"},
    {"au-imas-sydney-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","bcfcfbe57c80fb18e6ff190097050d158cabd031d4434f04156cd31147d33a13"},
    {"au-imas-townsville-shallow","IMAS native composite vertical reference (unspecified)",12,"australia","25008d928bfee5b06b603e15e02ef0dcc40f6e3dc6e9c5f548cca5e9712035d8"},
    {"gmrt-australia-gbr-edge","GMRT native vertical reference (unspecified)",12,"australia","5e9e97bc0865a0ddc85319929c34289e0edea9c77e62d84a84657d37d47bf48c"},
    {"gmrt-australia-perth-shelf","GMRT native vertical reference (unspecified)",12,"australia","70260b40792f3960153e79016dd92cfc9078cef7f8a86efa2f660b859f85c604"},
    {"gmrt-australia-sydney-shelf","GMRT native vertical reference (unspecified)",12,"australia","3ee822372670b7d30844a8e253f423bab547bcb122224c426d787f49d25ec10d"},
    {"gmrt-australia-tasmania-shelf","GMRT native vertical reference (unspecified)",12,"australia","31de5cdd0cd339728c8f70ca3f3392a76a7dab9957742089ec77a38dfbf679c9"},
    {"gmrt-europe-algarve","GMRT native vertical reference (unspecified)",12,"europe","30da99c73667b4281b5034678bb9b527a9062230a3845b01132a7c872dbcc0c4"},
    {"gmrt-europe-canary","GMRT native vertical reference (unspecified)",12,"europe","a2f295d01dcbfbd72de4a622f19d4a4ca30af49f2cebf3358a403029ea68d8cc"},
    {"gmrt-europe-crete","GMRT native vertical reference (unspecified)",12,"europe","1068eb4afec4a776fa03be520c9c0a914c293909734fd0f9841b11e56228acdd"},
    {"gmrt-europe-gibraltar","GMRT native vertical reference (unspecified)",12,"europe","d669b976c0c3577ae077b7594711a5cb51ee86d3dcb0d7e55468a0c334035f1f"},
    {"gmrt-japan-hokkaido-south","GMRT native vertical reference (unspecified)",12,"japan","62448c5a48d67e80f64e500240795ede62bd05dc4eeefc8ee8bb1cf432f1e59d"},
    {"gmrt-japan-kii","GMRT native vertical reference (unspecified)",12,"japan","fe542d75abf0ca337a8e164b2f92b6d470374312c03f8e959e20ec2ad12e3405"},
    {"gmrt-japan-okinawa-east","GMRT native vertical reference (unspecified)",12,"japan","6260621ac70d921f7c5c97e9b367e60a01af39071c1d2fd1cea5df1020ab2e45"},
    {"gmrt-japan-sagami","GMRT native vertical reference (unspecified)",12,"japan","c403be67f18450cb366b889bf80e50cce10eac075000e4bdda5b4d3a491b5fa8"},
    {"gmrt-japan-tohoku","GMRT native vertical reference (unspecified)",12,"japan","0cccc23c7aabf5e2e8c045b6190169debe37699cb420a9df2be1d6c46745125b"},
    {"uk-jncc-bassurelle-a","Local Chart Datum (CD)",12,"europe","1c58dca44ae07a3f972ed9551a4e0a44467c34eae099446e2c72636f8449f854","55dc00b7f0fad717f9af7247959712bbd5cceffc41d2baac1c32bc89c5eb7410"},
    {"uk-jncc-bassurelle-b","Local Chart Datum (CD)",12,"europe","1c58dca44ae07a3f972ed9551a4e0a44467c34eae099446e2c72636f8449f854","bf2ec36025a056175bb934483db6cf9e30a3cc1a10be5c92216858377ba6f24e"},
    {"au-imas-broome-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","9e779bbb0b2c67521d72b0292c99b71d8008b25c7c3da3a59f09997ba979fb39"},
    {"au-imas-fremantle-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","8200505dfeb6e345181a52ebfe43aa36b9120515290b3c2a8fbeb5877846c456"},
    {"au-imas-gold-coast-mesophotic","IMAS native composite vertical reference (unspecified)",12,"australia","b21d3953f683c10bbaf986730023da2f96d49cced86f218e16244489c4b6e662"},
    {"au-imas-ningaloo-rariphotic","IMAS native composite vertical reference (unspecified)",12,"australia","723c295dcb9ad1eaaa01a6b8bcd185956806f3051e2ed98f873b311a742421ba"},
    {"au-imas-pittwater-rariphotic","IMAS native composite vertical reference (unspecified)",12,"australia","e1c5900bc061fa70c77f9532074b31bfe01a67806e652a21e4c6126a1ca32c91"},
    {"au-imas-sydney-rariphotic","IMAS native composite vertical reference (unspecified)",12,"australia","cd1634db723af8a9277bb2b5b65ae602c06efb1456d343d790f0a7d89f00b6eb"},
    // END generated bathymetry rules
  };
  for(const auto& rule:rules) if(rule.id==id) return rule;
  throw std::runtime_error("unknown hydrographic source");
}
}
Json bandTable() {
  Json table = Json::array();
  unsigned n = 0;
  for (auto &b : bands)
    table.push_back({{"band", ++n}, {"name", b.name}, {"grid", b.step},
                     {"compilationScale", b.scale}, {"above", b.floor},
                     {"surface", b.surface}});
  return table;
}
std::string packUrl(Bounds b, const std::string &pack) {
  auto origin = [](double v, char negative, char positive) {
    int n = 15 * int(std::floor(v / 15));
    return std::string(1, n < 0 ? negative : positive) +
           std::to_string(std::abs(n));
  };
  // Catalogs own disjoint 15-degree pack squares at every scale.
  const std::string region =
      b[0] >= 90 && b[0] < 180 && b[1] >= -60 && b[1] < 0 ? "australia" :
      b[0] >= 120 && b[0] < 165 && b[1] >= 15 && b[1] < 60 ? "japan" :
      "europe";
  return "https://github.com/bareboat-necessities/osm-chart-tiles/releases/"
         "download/tiles-" + region + "-v6-" +
         origin(b[1], 's', 'n') + "-" + origin(b[0], 'w', 'e') + "/" + pack;
}
Tile tileIdentity(const std::string &id) {
  require(id.size() >= 11 && id.starts_with("b") && id[1] >= '1' &&
              id[1] <= '5' && id[2] == '_' && id.ends_with(".osea"),
          "invalid chart id");
  Tile t;
  t.id = id;
  t.band = id[1] - '0';
  auto step = bands[t.band - 1].step;
  const char *p = id.data() + 3, *end = id.data() + id.size() - 5;
  for (unsigned i = 0; i < 2; ++i) {
    int32_t n = 0;
    auto r = std::from_chars(p, end, n);
    require(r.ec == std::errc{} && std::string(p, r.ptr) == std::to_string(n) &&
                n % int(step * 1e7) == 0 &&
                (i ? r.ptr == end : r.ptr < end && *r.ptr == '_'),
            "invalid band grid coordinate");
    t.bounds[i] = n / 1e7;
    t.bounds[i + 2] = t.bounds[i] + step;
    if (!i) p = r.ptr + 1;
  }
  require(valid(t.bounds), "invalid chart bounds");
  t.display = t.bounds;
  return t;
}
Catalog Catalog::open(const std::filesystem::path &path, Limits limits) {
  require(std::filesystem::file_size(path) <= limits.catalogBytes,
          "catalog limit");
  std::ifstream f(path);
  require(f.good(), "cannot read catalog");
  auto j = Json::parse(f, [](int depth, Json::parse_event_t, Json &) {
    require(depth <= 40, "catalog too deep");
    return true;
  });
  require(j.at("format") == 6 && j.at("schema") == 6 &&
              j.at("coveragePolicy") == 3 && j.at("bands") == bandTable() &&
              j.at("tiles").is_array() && j.at("assets").is_object(),
          "unsupported scale catalog");
  Catalog c;
  std::set<std::string> ids;
  std::map<std::string, uint64_t> used;
  auto digest = [](const std::string &s) {
    return s.size() == 64 &&
           s.find_first_not_of("0123456789abcdef") == std::string::npos;
  };
  for (auto &row : j.at("tiles")) {
    auto t = tileIdentity(row.at("id"));
    const auto name = row.at("pack").get<std::string>();
    auto &a = j.at("assets").at(name);
    require(a.at("bytes").is_number_unsigned() &&
                a.at("band").is_number_unsigned() &&
                row.at("length").is_number_unsigned() &&
                row.at("offset").is_number_unsigned(),
            "invalid pack numbers");
    auto length = a.at("bytes").get<uint64_t>();
    require(name.size() == 69 && name.ends_with(".pack") &&
                digest(name.substr(0,64)) && a.at("sha256") == name.substr(0,64) &&
                length <= (128ull << 20) && a.at("band") == t.band &&
                a.at("url") == packUrl(t.bounds, name), "invalid chart pack");
    t.file = path.parent_path() / name;
    t.offset = row.at("offset").get<uint64_t>();
    t.length = row.at("length").get<uint64_t>();
    if (row.contains("depth")) {
      const auto &depth = row.at("depth");
      t.depthSha256 = depth.at("sha256").get<std::string>();
      require(digest(t.depthSha256) &&
                  depth.at("bytes").is_number_unsigned(),
              "invalid depth reference");
      t.depthBytes = depth.at("bytes").get<uint64_t>();
      require(t.depthBytes > 0 && t.depthBytes <= (128ull << 20),
              "invalid depth size");
      Json origins;
      if (depth.contains("sources")) {
        origins=depth.at("sources");
        require(origins.is_object() && origins.size()>=2 && origins.size()<=16 &&
                !depth.contains("source") && !depth.contains("datum"),"ambiguous depth sources");
      } else {
        origins[depth.at("source").get<std::string>()]=depth.at("datum");
      }
      for (const auto &[id,value]:origins.items()) {
        auto datum=value.get<std::string>();
        const auto &rule=depthRule(id);
        require((rule.bands & bandBit(t.band)) && !datum.empty() &&
                (rule.datum.empty() ? datum.size()<=48 : datum==rule.datum),
                "invalid depth source band or datum");
        if (!rule.region.empty()) {
          require(t.depthBytes <= modeledDepthLimit, "modeled depth size limit");
          const auto &meta=j.at("hydrography").at(id);
          require(a.at("url").get<std::string>().find("/tiles-"+std::string(rule.region)+"-v6-")!=std::string::npos &&
                  meta.at("dataset")==id && meta.at("datum")==datum &&
                  meta.at("sha256")==std::string(rule.sha) && meta.at("navigationSuitable")==false &&
                  (rule.raster.empty() || meta.at("rasterSha256")==std::string(rule.raster)) &&
                  meta.at("kind")=="modeled" && meta.at("units")=="m" &&
                  digest(meta.at("processingSha256").get<std::string>()),"invalid modeled depth metadata");
        } else require(origins.size()==1,"private sources cannot be mixed");
        if(!t.depthSource.empty()) t.depthSource+=",";
        t.depthSource+=id;
        if(t.depthDatum.empty()) t.depthDatum=datum;
        else if(t.depthDatum!=datum) t.depthDatum="mixed";
      }
    }
    const auto &counts = row.at("features");
    require(counts.is_array() && std::is_sorted(counts.begin(), counts.end()) &&
                (t.band <= 3 ? counts.size() == 1
                             : t.band == 4 && counts.size() == 2),
            "invalid chart views");
    t.sha256 = row.at("sha256");
    require(row.at("display").is_array() && row.at("display").size() == 4,
            "invalid chart display");
    t.display = row.at("display").get<Bounds>();
    require(ids.insert(t.id).second && digest(t.sha256) && valid(t.display) &&
                t.display[0] <= t.bounds[0] && t.display[1] <= t.bounds[1] &&
                t.display[2] >= t.bounds[2] && t.display[3] >= t.bounds[3],
            "invalid chart identity");
    auto &end = used[name];
    require(t.offset == end && t.length >= 64 && t.length <= limits.tileBytes &&
                t.length <= length - end, "bad chart interval");
    end += t.length;
    auto base = t.band;
    t.viewMask = base < 4 ? bandBit(base) : detailViews;
    for (const auto &n : counts) {
      require(n.is_number_unsigned() &&
                  n.get<uint64_t>() <= uint64_t(limits.maxBlocks) * 64,
              "invalid feature count");
      t.featureCount = n.get<uint64_t>();
      t.id[1] = char('0' + t.band);
      c.tiles.push_back(t);
      ++t.band;
    }
  }
  require(!used.empty() && used.size() == j.at("assets").size(),
          "missing or unused packs");
  for (auto &[key, end] : used)
    require(j.at("assets").at(key).at("bytes") == end, "unused pack bytes");
  j.erase("tiles");
  c.metadata = std::move(j);
  c.rebuildIndex();
  return c;
}
void Catalog::rebuildIndex() {
  // Build one balanced bounding-volume hierarchy per requested band for
  // nominal and display extents. Unlike a bin-per-cell display index this
  // uses O(n) memory even if a sector light spans hundreds of grid cells.
  indexedSize_ = 0;
  spatial_ = {};
  for (unsigned display = 0; display < 2; ++display) {
    auto extent = [&](size_t i) -> const Bounds & {
      return display ? tiles[i].display : tiles[i].bounds;
    };
    for (size_t i = 0; i < tiles.size(); ++i) {
      const auto &tile = tiles[i];
      require(tile.band >= 1 && tile.band <= bands.size() && valid(extent(i)),
              "invalid indexed tile");
      spatial_[display][tile.band - 1].order.push_back(i);
    }
    for (auto &index : spatial_[display]) {
      auto &order = index.order;
      auto &nodes = index.nodes;
      auto build = [&](auto &self, size_t begin, size_t end) -> void {
        auto box = extent(order[begin]);
        for (size_t i = begin + 1; i < end; ++i) {
          const auto &b = extent(order[i]);
          for (int axis = 0; axis < 2; ++axis) {
            box[axis] = std::min(box[axis], b[axis]);
            box[axis + 2] = std::max(box[axis + 2], b[axis + 2]);
          }
        }
        size_t node = nodes.size();
        nodes.push_back({box, begin, end, 0});
        if (end - begin <= 8) return;
        int axis = (box[3] - box[1] > box[2] - box[0]) ? 1 : 0;
        size_t middle = begin + (end - begin) / 2;
        std::nth_element(order.begin() + begin, order.begin() + middle,
                         order.begin() + end, [&](size_t a, size_t b) {
          const auto &x = extent(a), &y = extent(b);
          return x[axis] + x[axis + 2] < y[axis] + y[axis + 2];
        });
        self(self, begin, middle);
        nodes[node].right = nodes.size();
        self(self, middle, end);
      };
      if (!order.empty()) build(build, 0, order.size());
    }
  }
  indexedSize_ = tiles.size();
}
std::vector<Tile> Catalog::query(Bounds b, unsigned scale, bool display) const {
  require(valid(b), "invalid query");
  std::vector<Tile> hits;
  auto band = bandForScale(scale);
  if (indexedSize_ != tiles.size()) {
    // Preserve caller-constructed catalogs without an explicit rebuild.
    for (const auto &t : tiles)
      if (t.band == band &&
          intersects(b, display ? t.display : t.bounds))
        hits.push_back(t);
    return hits;
  }
  const auto &index = spatial_[display][band - 1];
  std::vector<size_t> selected;
  auto visit = [&](auto &self, size_t n) -> void {
    const auto &node = index.nodes[n];
    if (!intersects(b, node.bounds)) return;
    if (node.right) {
      self(self, n + 1);
      self(self, node.right);
    } else {
      for (size_t j = node.begin; j < node.end; ++j) {
        size_t i = index.order[j];
        if (intersects(b, display ? tiles[i].display : tiles[i].bounds))
          selected.push_back(i);
      }
    }
  };
  if (!index.nodes.empty()) visit(visit, 0);
  // Preserve the original catalog ordering (including boundary-touching tiles).
  std::sort(selected.begin(), selected.end());
  hits.reserve(selected.size());
  for (auto i : selected) hits.push_back(tiles[i]);
  return hits;
}
void verifyModeledDepth(const Tile &tile, const std::filesystem::path &path,
                        const Json &hydrography, std::stop_token stop) {
  auto first = tile.depthSource.substr(0, tile.depthSource.find(','));
  if (depthRule(first).region.empty()) return;
  Tile file;
  file.file = path;
  Limits limits;
  limits.tileBytes = modeledDepthLimit;
  Input input(file, limits);
  require(input.size == tile.depthBytes, "depth length mismatch");
  const auto data = input.get(0, input.size);
  require(sha(data) == tile.depthSha256, "depth digest mismatch");
  hydro::Cursor cursor{data};
  std::string sources, prior;
  while (cursor.pos < data.size()) {
    poll(stop);
    auto n = cursor.number(34u << 20);
    require(n <= data.size() - cursor.pos, "short depth block");
    auto begin = data.begin() + cursor.pos;
    auto block = hydro::decode(Bytes(begin, begin + n));
    cursor.pos += n;
    const auto id = block.source.at("dataset").get<std::string>();
    require(id > prior && block.source == hydrography.at(id) &&
            block.points.empty() && !block.shapes.empty(), "invalid depth attribution");
    if (!sources.empty()) sources += ',';
    sources += id;
    prior = id;
    for (const auto &shape : block.shapes) {
      require(shape.attributes.at("layer") == (shape.polygon ? "DEPARE" : "DEPCNT"),
              "invalid modeled feature");
      for (const auto &path : shape.paths)
        for (auto [x, y] : path)
          require(x / 1e7 >= tile.bounds[0] && x / 1e7 <= tile.bounds[2] &&
                  y / 1e7 >= tile.bounds[1] && y / 1e7 <= tile.bounds[3],
                  "depth geometry outside tile");
    }
  }
  require(sources == tile.depthSource, "depth source list mismatch");
}
void Catalog::verifyModeledDepths(std::stop_token stop) const {
  const Json empty;
  const auto &registry = metadata.contains("hydrography") ? metadata.at("hydrography") : empty;
  for (const auto &tile : tiles) {
    poll(stop);
    if (tile.depthSha256.empty() || tile.band == 5) continue; // shared with approach
    verifyModeledDepth(tile, tile.file.parent_path() / (tile.depthSha256 + ".depth.pack"), registry, stop);
  }
}
namespace {
Stats readFrames(const Tile &t, const Query &q, const Visitor &visit, Limits limits,
                 std::stop_token cancel, bool verifySlice) {
  poll(cancel);
  require(t.band && t.band <= bands.size() && valid(q.bounds), "invalid chart query");
  Input in(t, limits);
  if (verifySlice && !t.sha256.empty())
    require(sha(in.get(0, in.size)) == t.sha256, "tile digest mismatch");
  auto header = in.get(0, 28);
  auto views = le(header.data() + 6, 2), selected = bandBit(t.band);
  const bool shared = views & 256u;
  views &= ~256u;
  std::vector<Point> shore;
  require(le(header.data()) == 0x4145534f && le(header.data() + 4, 2) == 6 &&
              views == (t.band < 4 ? selected : detailViews) &&
              (views & selected) && (!t.viewMask || t.viewMask == views) &&
              (!q.scale || t.band == bandForScale(q.scale)),
          "invalid OSEA 6 view");
  auto box = bbox(header.data() + 8);
  require(box == t.bounds, "catalog tile mismatch");
  auto count = le(header.data() + 24);
  require(count && count <= limits.maxBlocks, "block count exceeds bounds");
  auto directory = in.get(28, 48ull * count);
  uint64_t next = 28 + directory.size(), thematic = 0;
  Stats stats;
  std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> ctx(ZSTD_createDCtx(),
                                                           ZSTD_freeDCtx);
  require(ctx && !ZSTD_isError(ZSTD_DCtx_setParameter(
                     ctx.get(), ZSTD_d_windowLogMax, limits.windowLog)),
          "invalid decoder limits");
  for (unsigned i = 0; i < count; ++i) {
    poll(cancel);
    auto p = directory.data() + 48ull * i;
    unsigned kind = p[0], mask = p[1], n = le(p + 2, 2), scale = le(p + 4),
             local = le(p + 44);
    auto bounds = bbox(p + 8);
    unsigned offset = le(p + 24), length = le(p + 28), raw = le(p + 32),
             core = le(p + 36), decoded = le(p + 40);
    require(mask && mask == blockViews(views, scale) && n &&
                (i == 0
                     ? kind == 0 && mask == views && !scale && !local && n <= 2
                     : kind == 1 && scale && local && local <= scale &&
                           (t.band >= 4 || local == scale) && n <= 64),
            "bad view directory");
    require(offset == next && core && core < length && decoded &&
                decoded < raw && length <= limits.blockBytes &&
                raw <= (kind ? limits.blockBytes : limits.surfaceBytes) &&
                next + length <= in.size,
            "invalid frame extent");
    next += length;
    // Counts describe the requested view. Cache admission must also check
    // both streams of blocks only used at finer scales.
    if (!(mask & selected) && !verifySlice)
      continue;
    if (kind && (mask & selected))
      thematic += n;
    scale = (mask & selected) ? viewScale(t.band, scale, local) : local;
    bool wanted = intersects(bounds, q.bounds) &&
                  (kind ? q.features && q.scale <= scale : q.surfaces);
    if (!wanted && !(!kind && shared && q.features))
      continue;
    bool inspection = wanted && q.inspection;
    auto charge = inspection ? raw : decoded;
    require(charge <= limits.totalBytes - stats.decoded,
            "decompression budget exceeded");
    auto bytes = inflate(in, ctx.get(), offset, core, decoded, cancel);
    std::vector<Feature> features(n);
    // Verification checks the mask but keeps every original vertex for
    // featureBounds, including vertices hidden by the Approach projection.
    auto remaining =
        decodePublic(bytes, features, kind, scale, cancel, limits,
                     !verifySlice && t.band == 4, shared ? &shore : nullptr);
    if (inspection) {
      auto extra = inflate(in, ctx.get(), uint64_t(offset) + core,
                           length - core, raw - decoded, cancel);
      decodeInspection(extra, features, cancel, remaining);
    }
    ++stats.blocks;
    stats.compressed += inspection ? length : core;
    stats.decoded += charge;
    if (!wanted)
      continue;
    for (auto &f : features) {
      if (!q.id.empty() && q.id != f.id)
        continue;
      require(!f.geometry.empty(), "empty geometry");
      if (!intersects(featureBounds(f, box), q.bounds))
        continue;
      ++stats.features;
      visit(std::move(f));
    }
  }
  require(next == in.size, "inconsistent tile length");
  require(!t.featureCount || *t.featureCount == thematic,
          "chart feature count mismatch");
  return stats;
}
} // namespace
Stats read(const Tile &t, const Query &q, Visitor visit, Limits limits,
           std::stop_token cancel) {
  return readFrames(t, q, visit, limits, cancel, false);
}
void verify(const Tile &t, Limits l, std::stop_token stop) {
  readFrames(t, {}, [](Feature &&) {}, l, stop, true);
}
} // namespace osea
