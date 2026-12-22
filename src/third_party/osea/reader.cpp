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
    {"au-hobart-reference-site1-2023","MSL",8,"australia","bb85f43c2e4f5b3d62fb5f9d206883b60a92751a375173d1405b7e5fdf81fcc3","9c61ce4e2798d0406ad08f63bee2d0e5ae87ad25c3d2d0f3e7ea6509b3d713d7"},
    {"au-hobart-reference-site2-2023","MSL",8,"australia","bb85f43c2e4f5b3d62fb5f9d206883b60a92751a375173d1405b7e5fdf81fcc3","886103f23cbcf777a2ac60b5c4f3a4c18d249628edac5e1bdc584f694a7ea8fd"},
    {"au-aho-reference-rottnest-site1-2023","MSL",8,"australia","7df43a828c1d5af8fe9c54b7df2fcd3b33f036229aa36002d75f10d5a681f8a4","fca4d88fc46956475f88a0a86774758ab607025bae4710926d051c2ef5eb5bea"},
    {"au-gulf-st-vincent-north-2020","MSL",12,"australia","7f26125b1613ee997a2e8a49d4719e7954c5b932334d65a148bba0256eee32eb","965276c73f1148b83fa43b5f57c3cdadcddfe4d29e5a4b50a8dbbf8ca147c4d4"},
    {"au-moreton-approaches-2023","MSL",12,"australia","abfe28b67b0b41c4c447d43a276e2a191940d878adef6add2ec7f2c8f55ba5a2","4ea894ef58255a80d4cd2146bde4a21ca8b97c3f1a010a6b274692d1402c23f9"},
    {"au-port-phillip-tielines-2021-sandringham","EGM2008",12,"australia","8c8cc5c3f6874eea23f2009d828030012681b5d7c96027a5102054b8af034018","09a02c72beda1cd14f837791e5d3ff740ee3ae36cae57d54c1820ee17ce02dad"},
    {"au-port-phillip-tielines-2021-st-leonards","EGM2008",12,"australia","8c8cc5c3f6874eea23f2009d828030012681b5d7c96027a5102054b8af034018","8c29a136d995f9f5126ecfa8d0f2ac3b8a91457935fe9a15dfd6b7938275c380"},
    {"au-cockburn-sound-2004","EGM2008",12,"australia","82131b86721c1b83c8e4f4ee119024b037706246d3ebe505d398a5e73fcbde09","b357917e383c808f63c951de21ed2d75b374b4b18910cd3548b564f31b889fb0"},
    {"au-port-phillip-drift-algae-2018","EGM2008",12,"australia","3883dfa4d5eaf7bccab2deae8e21e2566def0bc25105bded9dec86d234a252b6","35411365b8d1dc1224aad9f2982f1e9e130edd3a1a741f33d70ef9d6c121cf74"},
    {"au-portsea-hole-2018","EGM2008",12,"australia","a651f8723054873f4efbaa6938e614bc27f7af53e05fc9ce0e5464400e157e60","244d4f5f1590f8c8b13a151f44dc8e1e5abc238d5973682663625f5dbd8fb139"},
    {"au-rottnest-2010-si50","EGM2008",12,"australia","230b8a946ff94952b55e495b98cc7f3fbfbc6efe79c5c61a3faac2aa40a96cb2","f9adff85dd76b186e7f08b93427583f934ae2a2b5cb6592e5409d2f6101c33d2"},
    {"au-rottnest-2010-sj50","EGM2008",12,"australia","230b8a946ff94952b55e495b98cc7f3fbfbc6efe79c5c61a3faac2aa40a96cb2","8639f412a772e61ee6cf7bd37fcb7a5c80984b9af94f167209c20950bc27db2c"},
    {"au-sydney-harbour-2004","EGM2008",12,"australia","1fae1314cfdecc1e32c5cb0e1c79346773b6b62f234f01166f4ba7af6e14760b","17baa4320bd960b220bbfb1884796fbfe2185446cfe0d1d6df193abbead9fca8"},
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
    {"ga-perth-2026","MSL",14,"australia","a8d2b62d9d530042c00d7520e09e57defe6109d00300fa34cf6dbcc40843aeb9","a4e448f5305a770fb5cddf2538810f85ad7e80f9a5a1a3698d1e4887c4bed79f"},
    {"ga-australia-2026","MSL",15,"australia","4f1409ce9edcd451a850611791c300eeb383d905ce48fa1823a9b8ca5e6ddec6","105e3fa5db779f3d37f37451305fc66ba2bcf491918f07f3875bd9efe304baea"},
    {"gebco-2026-japan","MSL",7,"japan","0806f3c91426fc9f8cf4ae73bd64511f02f4964c494aa3160a8101ff99e4cc8a"},
    {"gebco-2026-australia","MSL",7,"australia","145618156590f79021fb179084c5f03a958cf09ee3e5843dc30977ea87b8e7d2"},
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
        require((rule.bands & bandBit(t.band)) && !datum.empty() && datum.size()<=48 &&
                (rule.datum.empty() || datum==rule.datum),"invalid depth source band or datum");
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
