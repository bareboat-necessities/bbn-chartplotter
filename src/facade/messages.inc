// Sorted by English UI text. Each row follows the language order below.
constexpr std::array languages{"en"sv, "es"sv, "fr"sv, "ru"sv, "de"sv, "pt"sv, "it"sv, "nl"sv, "nb"sv, "sv"sv, "fi"sv, "ja"sv, "ko"sv, "pl"sv, "uk"sv, "tr"sv, "ar"sv, "el"sv, "zh"sv, "fa"sv, "sr"sv, "cs"sv, "ro"sv, "hu"sv};
constexpr std::array<std::string_view, languages.size()> messages[]{
    {
        "2D shaded relief"sv, // en
        "Relieve sombreado 2D"sv, // es
        "Relief ombré 2D"sv, // fr
        "Теневой рельеф 2D"sv, // ru
        "2D-Schummerung"sv, // de
        "Relevo sombreado 2D"sv, // pt
        "Rilievo ombreggiato 2D"sv, // it
        "2D-schaduwreliëf"sv, // nl
        "2D-skyggerelieff"sv, // nb
        "2D-skuggrelief"sv, // sv
        "Varjostettu 2D-maasto"sv, // fi
        "2D陰影地形"sv, // ja
        "2D 음영 지형"sv, // ko
        "Cieniowanie 2D"sv, // pl
        "Тіньовий рельєф 2D"sv, // uk
        "2B gölgeli arazi"sv, // tr
        "تضاريس مظللة ثنائية الأبعاد"sv, // ar
        "Σκιασμένο ανάγλυφο 2D"sv, // el
        "二维晕渲地形"sv, // zh
        "سایه‌روشن دوبعدی"sv, // fa
        "Сенчени рељеф 2D"sv, // sr
        "Stínovaný reliéf 2D"sv, // cs
        "Relief umbrit 2D"sv, // ro
        "2D árnyékolt domborzat"sv, // hu
    },
    {
        "3D available"sv, // en
        "3D disponible"sv, // es
        "3D disponible"sv, // fr
        "Доступно 3D"sv, // ru
        "3D verfügbar"sv, // de
        "3D disponível"sv, // pt
        "3D disponibile"sv, // it
        "3D beschikbaar"sv, // nl
        "3D tilgjengelig"sv, // nb
        "3D tillgängligt"sv, // sv
        "3D saatavilla"sv, // fi
        "3D対応"sv, // ja
        "3D 지원"sv, // ko
        "Dostępne 3D"sv, // pl
        "Доступно 3D"sv, // uk
        "3B mevcut"sv, // tr
        "ثلاثي الأبعاد متاح"sv, // ar
        "Διαθέσιμο 3D"sv, // el
        "支持三维"sv, // zh
        "سه‌بعدی موجود است"sv, // fa
        "Доступан 3Д"sv, // sr
        "3D k dispozici"sv, // cs
        "3D disponibil"sv, // ro
        "3D elérhető"sv, // hu
    },
    {
        "3D relief"sv, // en
        "Relieve 3D"sv, // es
        "Relief 3D"sv, // fr
        "Рельеф 3D"sv, // ru
        "3D-Relief"sv, // de
        "Relevo 3D"sv, // pt
        "Rilievo 3D"sv, // it
        "3D-reliëf"sv, // nl
        "3D-relieff"sv, // nb
        "3D-relief"sv, // sv
        "3D-maasto"sv, // fi
        "3D地形"sv, // ja
        "3D 지형"sv, // ko
        "Rzeźba 3D"sv, // pl
        "Рельєф 3D"sv, // uk
        "3B arazi"sv, // tr
        "تضاريس ثلاثية الأبعاد"sv, // ar
        "Ανάγλυφο 3D"sv, // el
        "三维地形"sv, // zh
        "ناهمواری سه‌بعدی"sv, // fa
        "Рељеф 3D"sv, // sr
        "Reliéf 3D"sv, // cs
        "Relief 3D"sv, // ro
        "3D domborzat"sv, // hu
    },
    {
        "3D terrain exploration"sv, // en
        "Exploración 3D"sv, // es
        "Exploration 3D"sv, // fr
        "Обзор рельефа 3D"sv, // ru
        "3D-Geländeansicht"sv, // de
        "Exploração 3D"sv, // pt
        "Esplorazione 3D"sv, // it
        "3D-terreinverkenning"sv, // nl
        "3D-terrengvisning"sv, // nb
        "3D-terrängvy"sv, // sv
        "3D-maastonäkymä"sv, // fi
        "3D地形探索"sv, // ja
        "3D 지형 탐색"sv, // ko
        "Eksploracja 3D"sv, // pl
        "Огляд рельєфу 3D"sv, // uk
        "3B arazi keşfi"sv, // tr
        "استكشاف مجسم"sv, // ar
        "Εξερεύνηση 3D"sv, // el
        "三维地形探索"sv, // zh
        "کاوش سه‌بعدی"sv, // fa
        "Истраживање 3D"sv, // sr
        "Průzkum terénu 3D"sv, // cs
        "Explorare 3D"sv, // ro
        "3D terepszemle"sv, // hu
    },
    {
        "3D with chart fills"sv, // en
        "3D con rellenos"sv, // es
        "3D avec aplats"sv, // fr
        "3D с заливкой карт"sv, // ru
        "3D mit Flächen"sv, // de
        "3D com preenchimento"sv, // pt
        "3D con riempimenti"sv, // it
        "3D met kaartvlakken"sv, // nl
        "3D med kartflater"sv, // nb
        "3D med kartytor"sv, // sv
        "3D karttatäytöillä"sv, // fi
        "海図塗りつぶし付き3D"sv, // ja
        "해도 채움 3D"sv, // ko
        "3D z wypełnieniem"sv, // pl
        "3D із заливкою"sv, // uk
        "Dolgulu 3B"sv, // tr
        "عرض مجسم مع تعبئة"sv, // ar
        "3D με γεμίσματα"sv, // el
        "三维海图填充"sv, // zh
        "سه‌بعدی با رنگ نقشه"sv, // fa
        "3D са испуном"sv, // sr
        "3D s výplněmi"sv, // cs
        "3D cu umplere"sv, // ro
        "3D kitöltéssel"sv, // hu
    },
    {
        "6 minute course"sv, // en
        "Curso a 6 min"sv, // es
        "Route à 6 min"sv, // fr
        "Курс на 6 мин"sv, // ru
        "6-Minuten-Kurs"sv, // de
        "Curso em 6 min"sv, // pt
        "Rotta a 6 min"sv, // it
        "Koers over 6 min"sv, // nl
        "Kurs 6 min"sv, // nb
        "Kurs 6 min"sv, // sv
        "Suunta 6 min"sv, // fi
        "6分間の進路"sv, // ja
        "6분 항로"sv, // ko
        "Kurs na 6 min"sv, // pl
        "Курс на 6 хв"sv, // uk
        "6 dakikalık rota"sv, // tr
        "مسار ٦ دقائق"sv, // ar
        "Πορεία 6 λεπτών"sv, // el
        "6 分钟航向"sv, // zh
        "مسیر ۶ دقیقه‌ای"sv, // fa
        "Курс за 6 мин"sv, // sr
        "Kurz na 6 min"sv, // cs
        "Curs la 6 min"sv, // ro
        "6 perces irány"sv, // hu
    },
    {
        "About {} h {} min left"sv, // en
        "Quedan unas {} h {} min"sv, // es
        "Encore environ {} h {} min"sv, // fr
        "Ещё около {} ч {} мин"sv, // ru
        "Noch ca. {} Std. {} Min."sv, // de
        "Faltam cerca de {} h {} min"sv, // pt
        "Ancora circa {} h {} min"sv, // it
        "Nog ca. {} u {} min"sv, // nl
        "Ca. {} t {} min igjen"sv, // nb
        "Ca {} h {} min kvar"sv, // sv
        "Noin {} t {} min jäljellä"sv, // fi
        "残り約{}時間{}分"sv, // ja
        "약 {}시간 {}분 남음"sv, // ko
        "Pozostało ok. {} godz. {} min"sv, // pl
        "Ще близько {} год {} хв"sv, // uk
        "Yaklaşık {} sa {} dk kaldı"sv, // tr
        "تبقى نحو {} س و{} د"sv, // ar
        "Περίπου {} ώρ. {} λεπτά ακόμα"sv, // el
        "约剩 {} 小时 {} 分钟"sv, // zh
        "حدود {} ساعت و {} دقیقه مانده"sv, // fa
        "Још око {} ч {} мин"sv, // sr
        "Zbývá asi {} h {} min"sv, // cs
        "Mai sunt circa {} h {} min"sv, // ro
        "Kb. {} óra {} perc van hátra"sv, // hu
    },
    {
        "About {} min left"sv, // en
        "Quedan unos {} min"sv, // es
        "Encore environ {} min"sv, // fr
        "Ещё около {} мин"sv, // ru
        "Noch ca. {} Min."sv, // de
        "Faltam cerca de {} min"sv, // pt
        "Ancora circa {} min"sv, // it
        "Nog ca. {} min"sv, // nl
        "Ca. {} min igjen"sv, // nb
        "Ca {} min kvar"sv, // sv
        "Noin {} min jäljellä"sv, // fi
        "残り約{}分"sv, // ja
        "약 {}분 남음"sv, // ko
        "Pozostało ok. {} min"sv, // pl
        "Ще близько {} хв"sv, // uk
        "Yaklaşık {} dk kaldı"sv, // tr
        "تبقى نحو {} د"sv, // ar
        "Περίπου {} λεπτά ακόμα"sv, // el
        "约剩 {} 分钟"sv, // zh
        "حدود {} دقیقه مانده"sv, // fa
        "Још око {} мин"sv, // sr
        "Zbývá asi {} min"sv, // cs
        "Mai sunt circa {} min"sv, // ro
        "Kb. {} perc van hátra"sv, // hu
    },
    {
        "About {} sec left"sv, // en
        "Quedan unos {} s"sv, // es
        "Encore environ {} s"sv, // fr
        "Ещё около {} с"sv, // ru
        "Noch ca. {} Sek."sv, // de
        "Faltam cerca de {} s"sv, // pt
        "Ancora circa {} s"sv, // it
        "Nog ca. {} sec"sv, // nl
        "Ca. {} s igjen"sv, // nb
        "Ca {} s kvar"sv, // sv
        "Noin {} s jäljellä"sv, // fi
        "残り約{}秒"sv, // ja
        "약 {}초 남음"sv, // ko
        "Pozostało ok. {} s"sv, // pl
        "Ще близько {} с"sv, // uk
        "Yaklaşık {} sn kaldı"sv, // tr
        "تبقى نحو {} ث"sv, // ar
        "Περίπου {} δευτ. ακόμα"sv, // el
        "约剩 {} 秒"sv, // zh
        "حدود {} ثانیه مانده"sv, // fa
        "Још око {} с"sv, // sr
        "Zbývá asi {} s"sv, // cs
        "Mai sunt circa {} s"sv, // ro
        "Kb. {} mp van hátra"sv, // hu
    },
    {
        "Above waterline"sv, // en
        "Sobre la línea de flotación"sv, // es
        "Au-dessus de la flottaison"sv, // fr
        "Выше ватерлинии"sv, // ru
        "Über der Wasserlinie"sv, // de
        "Acima da linha de água"sv, // pt
        "Sopra la linea di galleggiamento"sv, // it
        "Boven de waterlijn"sv, // nl
        "Over vannlinjen"sv, // nb
        "Över vattenlinjen"sv, // sv
        "Vesilinjan yläpuolella"sv, // fi
        "水線より上"sv, // ja
        "수면 위"sv, // ko
        "Powyżej linii wodnej"sv, // pl
        "Вище ватерлінії"sv, // uk
        "Su hattının üstünde"sv, // tr
        "فوق خط الماء"sv, // ar
        "Πάνω από την ίσαλο"sv, // el
        "水线以上"sv, // zh
        "بالای خط آب"sv, // fa
        "Изнад водене линије"sv, // sr
        "Nad čarou ponoru"sv, // cs
        "Deasupra liniei de plutire"sv, // ro
        "Vízvonal felett"sv, // hu
    },
    {
        "Accuracy"sv, // en
        "Precisión"sv, // es
        "Précision"sv, // fr
        "Точность"sv, // ru
        "Genauigkeit"sv, // de
        "Precisão"sv, // pt
        "Precisione"sv, // it
        "Precisie"sv, // nl
        "Nøyaktighet"sv, // nb
        "Noggrannhet"sv, // sv
        "Tarkkuus"sv, // fi
        "精度"sv, // ja
        "정확도"sv, // ko
        "Dokładność"sv, // pl
        "Точність"sv, // uk
        "Doğruluk"sv, // tr
        "الدقة"sv, // ar
        "Ακρίβεια"sv, // el
        "精度"sv, // zh
        "دقت"sv, // fa
        "Тачност"sv, // sr
        "Přesnost"sv, // cs
        "Precizie"sv, // ro
        "Pontosság"sv, // hu
    },
    {
        "Accuracy circle"sv, // en
        "Círculo de precisión"sv, // es
        "Cercle de précision"sv, // fr
        "Круг точности"sv, // ru
        "Genauigkeitskreis"sv, // de
        "Círculo de precisão"sv, // pt
        "Cerchio di precisione"sv, // it
        "Nauwkeurigheidscirkel"sv, // nl
        "Nøyaktighetssirkel"sv, // nb
        "Noggrannhetscirkel"sv, // sv
        "Tarkkuusympyrä"sv, // fi
        "精度円"sv, // ja
        "정확도 원"sv, // ko
        "Okrąg dokładności"sv, // pl
        "Коло точності"sv, // uk
        "Doğruluk çemberi"sv, // tr
        "دائرة الدقة"sv, // ar
        "Κύκλος ακρίβειας"sv, // el
        "精度圆"sv, // zh
        "دایره دقت"sv, // fa
        "Круг тачности"sv, // sr
        "Kruh přesnosti"sv, // cs
        "Cerc de precizie"sv, // ro
        "Pontossági kör"sv, // hu
    },
    {
        "Active"sv, // en
        "Activa"sv, // es
        "Actif"sv, // fr
        "Активен"sv, // ru
        "Aktiv"sv, // de
        "Ativa"sv, // pt
        "Attivo"sv, // it
        "Actief"sv, // nl
        "Aktivt"sv, // nb
        "Aktivt"sv, // sv
        "Aktiivi"sv, // fi
        "有効"sv, // ja
        "활성"sv, // ko
        "Aktywna"sv, // pl
        "Активний"sv, // uk
        "Etkin"sv, // tr
        "نشطة"sv, // ar
        "Ενεργό"sv, // el
        "当前"sv, // zh
        "فعال"sv, // fa
        "Активан"sv, // sr
        "Aktivní"sv, // cs
        "Activ"sv, // ro
        "Aktív"sv, // hu
    },
    {
        "Add"sv, // en
        "Añadir"sv, // es
        "Ajouter"sv, // fr
        "Добавить"sv, // ru
        "Hinzufügen"sv, // de
        "Adicionar"sv, // pt
        "Aggiungi"sv, // it
        "Toevoegen"sv, // nl
        "Legg til"sv, // nb
        "Lägg till"sv, // sv
        "Lisää"sv, // fi
        "追加"sv, // ja
        "추가"sv, // ko
        "Dodaj"sv, // pl
        "Додати"sv, // uk
        "Ekle"sv, // tr
        "إضافة"sv, // ar
        "Προσθήκη"sv, // el
        "添加"sv, // zh
        "افزودن"sv, // fa
        "Додај"sv, // sr
        "Přidat"sv, // cs
        "Adaugă"sv, // ro
        "Hozzáadás"sv, // hu
    },
    {
        "Add all charts"sv, // en
        "Añadir todas"sv, // es
        "Ajouter toutes les cartes"sv, // fr
        "Добавить все карты"sv, // ru
        "Alle hinzufügen"sv, // de
        "Adicionar todas as cartas"sv, // pt
        "Aggiungi tutte le carte"sv, // it
        "Alle kaarten toevoegen"sv, // nl
        "Legg til alle kart"sv, // nb
        "Lägg till alla sjökort"sv, // sv
        "Lisää kaikki kartat"sv, // fi
        "すべての海図を追加"sv, // ja
        "모든 해도 추가"sv, // ko
        "Dodaj wszystkie mapy"sv, // pl
        "Додати всі карти"sv, // uk
        "Tüm haritaları ekle"sv, // tr
        "أضف كل الخرائط"sv, // ar
        "Προσθήκη όλων των χαρτών"sv, // el
        "添加所有海图"sv, // zh
        "افزودن همه نقشه‌ها"sv, // fa
        "Додај све карте"sv, // sr
        "Přidat všechny mapy"sv, // cs
        "Adaugă toate hărțile"sv, // ro
        "Minden térkép hozzáadása"sv, // hu
    },
    {
        "Add at center"sv, // en
        "En centro"sv, // es
        "Au centre"sv, // fr
        "В центре"sv, // ru
        "In der Mitte"sv, // de
        "No centro"sv, // pt
        "Al centro"sv, // it
        "In midden"sv, // nl
        "I midten"sv, // nb
        "I mitten"sv, // sv
        "Keskelle"sv, // fi
        "中央に追加"sv, // ja
        "중앙 추가"sv, // ko
        "W środku"sv, // pl
        "У центрі"sv, // uk
        "Merkeze"sv, // tr
        "في المركز"sv, // ar
        "Στο κέντρο"sv, // el
        "中心添加"sv, // zh
        "در مرکز"sv, // fa
        "У средини"sv, // sr
        "Ve středu"sv, // cs
        "În centru"sv, // ro
        "Középre"sv, // hu
    },
    {
        "Add regional charts or keep the basemap."sv, // en
        "Añade cartas regionales o usa el mapa mundial."sv, // es
        "Ajoutez des cartes régionales ou gardez le fond mondial."sv, // fr
        "Добавьте карты районов или оставьте карту мира."sv, // ru
        "Regionale Karten hinzufügen oder Weltkarte verwenden."sv, // de
        "Adicione cartas regionais ou mantenha o mapa mundial."sv, // pt
        "Aggiungi carte locali o mantieni la carta base."sv, // it
        "Voeg regiokaarten toe of houd de wereldkaart."sv, // nl
        "Legg til lokale kart eller behold verdenskartet."sv, // nb
        "Lägg till lokala sjökort eller behåll världskartan."sv, // sv
        "Lisää aluekarttoja tai pidä maailmankartta."sv, // fi
        "地域の海図を追加するか、世界基本図のみを使います。"sv, // ja
        "지역 해도를 추가하거나 세계 기본 지도를 유지하세요."sv, // ko
        "Dodaj mapy regionalne lub zostaw mapę świata."sv, // pl
        "Додайте карти районів або залиште карту світу."sv, // uk
        "Bölgesel harita ekleyin veya dünya haritasını koruyun."sv, // tr
        "أضف خرائط إقليمية أو احتفظ بخريطة العالم."sv, // ar
        "Προσθέστε τοπικούς χάρτες ή κρατήστε τον παγκόσμιο."sv, // el
        "添加区域海图或保留世界底图。"sv, // zh
        "نقشه‌های منطقه‌ای را اضافه کنید یا نقشه جهان را نگه دارید."sv, // fa
        "Додајте регионалне карте или задржите карту света."sv, // sr
        "Přidejte regionální mapy nebo ponechte mapu světa."sv, // cs
        "Adăugați hărți regionale sau păstrați harta lumii."sv, // ro
        "Adjon hozzá helyi térképeket, vagy tartsa meg a világtérképet."sv, // hu
    },
    {
        "Add to cart"sv, // en
        "Añadir a la cesta"sv, // es
        "Ajouter au panier"sv, // fr
        "В корзину"sv, // ru
        "Zur Auswahl"sv, // de
        "Adicionar ao carrinho"sv, // pt
        "Aggiungi al carrello"sv, // it
        "In winkelwagen"sv, // nl
        "Legg i kurven"sv, // nb
        "Lägg i varukorgen"sv, // sv
        "Lisää koriin"sv, // fi
        "カートに追加"sv, // ja
        "장바구니에 담기"sv, // ko
        "Dodaj do koszyka"sv, // pl
        "Додати в кошик"sv, // uk
        "Sepete ekle"sv, // tr
        "أضف إلى السلة"sv, // ar
        "Στο καλάθι"sv, // el
        "加入购物车"sv, // zh
        "افزودن به سبد"sv, // fa
        "Додај у корпу"sv, // sr
        "Do košíku"sv, // cs
        "Adaugă în coș"sv, // ro
        "Kosárba"sv, // hu
    },
    {
        "Add two points"sv, // en
        "Añada dos puntos"sv, // es
        "Ajouter deux points"sv, // fr
        "Добавьте две точки"sv, // ru
        "Zwei Punkte setzen"sv, // de
        "Adicione dois pontos"sv, // pt
        "Aggiungi due punti"sv, // it
        "Voeg twee punten toe"sv, // nl
        "Legg til to punkter"sv, // nb
        "Lägg till två punkter"sv, // sv
        "Lisää kaksi pistettä"sv, // fi
        "2点を追加"sv, // ja
        "두 지점 추가"sv, // ko
        "Dodaj dwa punkty"sv, // pl
        "Додайте дві точки"sv, // uk
        "İki nokta ekle"sv, // tr
        "أضف نقطتين"sv, // ar
        "Δύο σημεία"sv, // el
        "添加两个航点"sv, // zh
        "دو نقطه بیفزایید"sv, // fa
        "Додај две тачке"sv, // sr
        "Přidat dva body"sv, // cs
        "Adaugă două puncte"sv, // ro
        "Két pont szükséges"sv, // hu
    },
    {
        "Aft"sv, // en
        "Popa"sv, // es
        "Arrière"sv, // fr
        "К корме"sv, // ru
        "Achtern"sv, // de
        "À ré"sv, // pt
        "Verso poppa"sv, // it
        "Achteruit"sv, // nl
        "Akterover"sv, // nb
        "Akterut"sv, // sv
        "Perään"sv, // fi
        "後方"sv, // ja
        "뒤쪽"sv, // ko
        "Ku rufie"sv, // pl
        "До корми"sv, // uk
        "Kıça"sv, // tr
        "للخلف"sv, // ar
        "Προς πρύμνη"sv, // el
        "向后"sv, // zh
        "به عقب"sv, // fa
        "Ка крми"sv, // sr
        "K zádi"sv, // cs
        "Spre pupa"sv, // ro
        "Hátra"sv, // hu
    },
    {
        "Age"sv, // en
        "Antigüedad"sv, // es
        "Âge"sv, // fr
        "Давность"sv, // ru
        "Alter"sv, // de
        "Idade"sv, // pt
        "Età"sv, // it
        "Leeftijd"sv, // nl
        "Alder"sv, // nb
        "Ålder"sv, // sv
        "Ikä"sv, // fi
        "経過"sv, // ja
        "경과"sv, // ko
        "Wiek"sv, // pl
        "Давність"sv, // uk
        "Yaş"sv, // tr
        "العمر"sv, // ar
        "Ηλικία"sv, // el
        "时龄"sv, // zh
        "سن"sv, // fa
        "Старост"sv, // sr
        "Stáří"sv, // cs
        "Vechime"sv, // ro
        "Kor"sv, // hu
    },
    {
        "Air draft"sv, // en
        "Calado aéreo"sv, // es
        "Tirant d’air"sv, // fr
        "Надводная высота"sv, // ru
        "Durchfahrtshöhe"sv, // de
        "Calado aéreo"sv, // pt
        "Tirante d’aria"sv, // it
        "Kruiphoogte"sv, // nl
        "Høyde over vann"sv, // nb
        "Höjd över vatten"sv, // sv
        "Korkeus vedestä"sv, // fi
        "水面上の高さ"sv, // ja
        "수면 위 높이"sv, // ko
        "Wysokość nad wodą"sv, // pl
        "Висота над водою"sv, // uk
        "Su üstü yüksekliği"sv, // tr
        "الارتفاع فوق الماء"sv, // ar
        "Ύψος από το νερό"sv, // el
        "水面以上高度"sv, // zh
        "ارتفاع از آب"sv, // fa
        "Висина над водом"sv, // sr
        "Výška nad vodou"sv, // cs
        "Înălțime deasupra apei"sv, // ro
        "Víz feletti magasság"sv, // hu
    },
    {
        "All charts in this folder"sv, // en
        "Importar todos los paquetes de esta carpeta"sv, // es
        "Toutes les cartes du dossier"sv, // fr
        "Все карты в этой папке"sv, // ru
        "Alle Pakete im Ordner importieren"sv, // de
        "Todas as cartas desta pasta"sv, // pt
        "Tutte le carte nella cartella"sv, // it
        "Alle kaarten in deze map"sv, // nl
        "Alle kart i mappen"sv, // nb
        "Alla sjökort i mappen"sv, // sv
        "Kaikki kansion kartat"sv, // fi
        "このフォルダーのすべての海図"sv, // ja
        "이 폴더의 모든 해도"sv, // ko
        "Wszystkie mapy w folderze"sv, // pl
        "Усі карти в цій теці"sv, // uk
        "Klasördeki tüm haritalar"sv, // tr
        "كل خرائط هذا المجلد"sv, // ar
        "Όλοι οι χάρτες του φακέλου"sv, // el
        "此文件夹中的所有海图"sv, // zh
        "همه نقشه‌های این پوشه"sv, // fa
        "Све карте из фасцикле"sv, // sr
        "Všechny mapy ve složce"sv, // cs
        "Toate hărțile din dosar"sv, // ro
        "A mappa összes térképe"sv, // hu
    },
    {
        "All downloads busy"sv, // en
        "Descargas en curso"sv, // es
        "Téléchargements en cours"sv, // fr
        "Все загрузки заняты"sv, // ru
        "Alle Downloads belegt"sv, // de
        "Transferências ocupadas"sv, // pt
        "Download occupati"sv, // it
        "Alle downloads bezet"sv, // nl
        "Alle nedlastinger opptatt"sv, // nb
        "Alla hämtningar upptagna"sv, // sv
        "Lataukset varattu"sv, // fi
        "他のダウンロードを待機中"sv, // ja
        "다른 다운로드 대기 중"sv, // ko
        "Pobieranie zajęte"sv, // pl
        "Усі завантаження зайняті"sv, // uk
        "İndirmeler meşgul"sv, // tr
        "جميع التنزيلات مشغولة"sv, // ar
        "Όλες οι λήψεις σε χρήση"sv, // el
        "所有下载通道均在使用"sv, // zh
        "همه دانلودها مشغولند"sv, // fa
        "Сва преузимања су заузета"sv, // sr
        "Stahování je obsazeno"sv, // cs
        "Toate descărcările sunt ocupate"sv, // ro
        "Minden letöltés foglalt"sv, // hu
    },
    {
        "Allow live downloads"sv, // en
        "Permitir descargas en directo"sv, // es
        "Autoriser les téléchargements en direct"sv, // fr
        "Разрешить загрузку в реальном времени"sv, // ru
        "Live-Downloads erlauben"sv, // de
        "Permitir transferências em tempo real"sv, // pt
        "Consenti download in tempo reale"sv, // it
        "Live downloaden toestaan"sv, // nl
        "Tillat direkte nedlasting"sv, // nb
        "Tillåt direkthämtning"sv, // sv
        "Salli reaaliaikaiset lataukset"sv, // fi
        "リアルタイムのダウンロードを許可"sv, // ja
        "실시간 다운로드 허용"sv, // ko
        "Zezwalaj na pobieranie na żywo"sv, // pl
        "Дозволити завантаження наживо"sv, // uk
        "Canlı indirmelere izin ver"sv, // tr
        "السماح بالتنزيل المباشر"sv, // ar
        "Άμεσες λήψεις"sv, // el
        "允许实时下载"sv, // zh
        "اجازه دانلود زنده"sv, // fa
        "Дозволи преузимање уживо"sv, // sr
        "Povolit průběžné stahování"sv, // cs
        "Permite descărcări în timp real"sv, // ro
        "Élő letöltések engedélyezése"sv, // hu
    },
    {
        "Almost done"sv, // en
        "Casi listo"sv, // es
        "Presque terminé"sv, // fr
        "Почти готово"sv, // ru
        "Fast fertig"sv, // de
        "Quase pronto"sv, // pt
        "Quasi finito"sv, // it
        "Bijna klaar"sv, // nl
        "Nesten ferdig"sv, // nb
        "Snart klar"sv, // sv
        "Melkein valmis"sv, // fi
        "まもなく完了"sv, // ja
        "거의 완료"sv, // ko
        "Prawie gotowe"sv, // pl
        "Майже готово"sv, // uk
        "Bitmek üzere"sv, // tr
        "أوشك على الانتهاء"sv, // ar
        "Σχεδόν έτοιμο"sv, // el
        "即将完成"sv, // zh
        "تقریباً تمام شد"sv, // fa
        "Скоро готово"sv, // sr
        "Téměř hotovo"sv, // cs
        "Aproape gata"sv, // ro
        "Majdnem kész"sv, // hu
    },
    {
        "Antenna elevation"sv, // en
        "Elevación de la antena"sv, // es
        "Hauteur de l’antenne"sv, // fr
        "Высота антенны"sv, // ru
        "Antennenhöhe"sv, // de
        "Altura da antena"sv, // pt
        "Altezza dell’antenna"sv, // it
        "Antennehoogte"sv, // nl
        "Antennehøyde"sv, // nb
        "Antennhöjd"sv, // sv
        "Antennin korkeus"sv, // fi
        "アンテナの高さ"sv, // ja
        "안테나 높이"sv, // ko
        "Wysokość anteny"sv, // pl
        "Висота антени"sv, // uk
        "Anten yüksekliği"sv, // tr
        "ارتفاع الهوائي"sv, // ar
        "Ύψος κεραίας"sv, // el
        "天线高度"sv, // zh
        "ارتفاع آنتن"sv, // fa
        "Висина антене"sv, // sr
        "Výška antény"sv, // cs
        "Înălțimea antenei"sv, // ro
        "Antenna magassága"sv, // hu
    },
    {
        "Apply"sv, // en
        "Aplicar"sv, // es
        "Appliquer"sv, // fr
        "Применить"sv, // ru
        "Anwenden"sv, // de
        "Aplicar"sv, // pt
        "Applica"sv, // it
        "Toepassen"sv, // nl
        "Bruk"sv, // nb
        "Tillämpa"sv, // sv
        "Käytä"sv, // fi
        "適用"sv, // ja
        "적용"sv, // ko
        "Zastosuj"sv, // pl
        "Застосувати"sv, // uk
        "Uygula"sv, // tr
        "تطبيق"sv, // ar
        "Εφαρμογή"sv, // el
        "应用"sv, // zh
        "اعمال"sv, // fa
        "Примени"sv, // sr
        "Použít"sv, // cs
        "Aplică"sv, // ro
        "Alkalmaz"sv, // hu
    },
    {
        "Approximate coverage"sv, // en
        "Cobertura aproximada"sv, // es
        "Couverture approximative"sv, // fr
        "Примерное покрытие"sv, // ru
        "Ungefähre Abdeckung"sv, // de
        "Cobertura aproximada"sv, // pt
        "Copertura indicativa"sv, // it
        "Geschatte dekking"sv, // nl
        "Omtrentlig dekning"sv, // nb
        "Ungefärlig täckning"sv, // sv
        "Arvioitu kattavuus"sv, // fi
        "おおよその範囲"sv, // ja
        "대략적인 범위"sv, // ko
        "Przybliżony zasięg"sv, // pl
        "Приблизне покриття"sv, // uk
        "Yaklaşık kapsam"sv, // tr
        "التغطية التقريبية"sv, // ar
        "Κάλυψη κατά προσέγγιση"sv, // el
        "大致覆盖范围"sv, // zh
        "پوشش تقریبی"sv, // fa
        "Приближна покривеност"sv, // sr
        "Přibližné pokrytí"sv, // cs
        "Acoperire aproximativă"sv, // ro
        "Hozzávetőleges lefedettség"sv, // hu
    },
    {
        "Arrival confirmation unavailable"sv, // en
        "No se puede confirmar la llegada"sv, // es
        "Arrivée impossible à confirmer"sv, // fr
        "Нельзя подтвердить прибытие"sv, // ru
        "Ankunft nicht bestätigbar"sv, // de
        "Não é possível confirmar a chegada"sv, // pt
        "Arrivo non confermabile"sv, // it
        "Aankomst niet te bevestigen"sv, // nl
        "Ankomst kan ikke bekreftes"sv, // nb
        "Ankomst kan inte bekräftas"sv, // sv
        "Saapumista ei voi vahvistaa"sv, // fi
        "到着を確認できません"sv, // ja
        "도착을 확인할 수 없음"sv, // ko
        "Nie można potwierdzić przybycia"sv, // pl
        "Неможливо підтвердити прибуття"sv, // uk
        "Varış doğrulanamıyor"sv, // tr
        "لا يمكن تأكيد الوصول"sv, // ar
        "Αδύνατη η επιβεβαίωση άφιξης"sv, // el
        "无法确认到达"sv, // zh
        "تأیید رسیدن ممکن نیست"sv, // fa
        "Није могуће потврдити долазак"sv, // sr
        "Příjezd nelze potvrdit"sv, // cs
        "Sosirea nu poate fi confirmată"sv, // ro
        "Az érkezés nem igazolható"sv, // hu
    },
    {
        "Arrived"sv, // en
        "Llegada"sv, // es
        "Arrivée"sv, // fr
        "Прибытие"sv, // ru
        "Ankunft"sv, // de
        "Chegada"sv, // pt
        "Arrivo"sv, // it
        "Aankomst"sv, // nl
        "Ankomst"sv, // nb
        "Framme"sv, // sv
        "Perillä"sv, // fi
        "到着"sv, // ja
        "도착"sv, // ko
        "Przybycie"sv, // pl
        "Прибуття"sv, // uk
        "Varış"sv, // tr
        "وصول"sv, // ar
        "Άφιξη"sv, // el
        "已到达"sv, // zh
        "رسیدیم"sv, // fa
        "Долазак"sv, // sr
        "Příjezd"sv, // cs
        "Sosire"sv, // ro
        "Érkezés"sv, // hu
    },
    {
        "Arriving"sv, // en
        "Llegada"sv, // es
        "Arrivée"sv, // fr
        "Конечный"sv, // ru
        "Ankunft"sv, // de
        "Chegada"sv, // pt
        "Arrivo"sv, // it
        "Aankomst"sv, // nl
        "Ankomst"sv, // nb
        "Ankomst"sv, // sv
        "Tulo"sv, // fi
        "到着方位"sv, // ja
        "도착"sv, // ko
        "Końcowy"sv, // pl
        "Кінцевий"sv, // uk
        "Varış"sv, // tr
        "الوصول"sv, // ar
        "Άφιξη"sv, // el
        "到达方位"sv, // zh
        "رسیدن"sv, // fa
        "Долазни"sv, // sr
        "Konečný"sv, // cs
        "Sosire"sv, // ro
        "Érkezés"sv, // hu
    },
    {
        "At waterline"sv, // en
        "En la línea de flotación"sv, // es
        "À la flottaison"sv, // fr
        "На ватерлинии"sv, // ru
        "Auf der Wasserlinie"sv, // de
        "Na linha de água"sv, // pt
        "Alla linea di galleggiamento"sv, // it
        "Op de waterlijn"sv, // nl
        "Ved vannlinjen"sv, // nb
        "Vid vattenlinjen"sv, // sv
        "Vesilinjalla"sv, // fi
        "水線上"sv, // ja
        "수면과 같은 높이"sv, // ko
        "Na linii wodnej"sv, // pl
        "На ватерлінії"sv, // uk
        "Su hattı seviyesinde"sv, // tr
        "عند خط الماء"sv, // ar
        "Στην ίσαλο"sv, // el
        "与水线齐平"sv, // zh
        "روی خط آب"sv, // fa
        "На воденој линији"sv, // sr
        "Na čáře ponoru"sv, // cs
        "La linia de plutire"sv, // ro
        "A vízvonalon"sv, // hu
    },
    {
        "Australia"sv, // en
        "Australia"sv, // es
        "Australie"sv, // fr
        "Австралия"sv, // ru
        "Australien"sv, // de
        "Austrália"sv, // pt
        "Australia"sv, // it
        "Australië"sv, // nl
        "Australia"sv, // nb
        "Australien"sv, // sv
        "Australia"sv, // fi
        "オーストラリア"sv, // ja
        "호주"sv, // ko
        "Australia"sv, // pl
        "Австралія"sv, // uk
        "Avustralya"sv, // tr
        "أستراليا"sv, // ar
        "Αυστραλία"sv, // el
        "澳大利亚"sv, // zh
        "استرالیا"sv, // fa
        "Аустралија"sv, // sr
        "Austrálie"sv, // cs
        "Australia"sv, // ro
        "Ausztrália"sv, // hu
    },
    {
        "Auto"sv, // en
        "Auto"sv, // es
        "Auto"sv, // fr
        "Авто"sv, // ru
        "Auto"sv, // de
        "Auto"sv, // pt
        "Auto"sv, // it
        "Auto"sv, // nl
        "Auto"sv, // nb
        "Auto"sv, // sv
        "Auto"sv, // fi
        "自動"sv, // ja
        "자동"sv, // ko
        "Auto"sv, // pl
        "Авто"sv, // uk
        "Oto"sv, // tr
        "تلقائي"sv, // ar
        "Αυτόμ."sv, // el
        "自动"sv, // zh
        "خودکار"sv, // fa
        "Ауто"sv, // sr
        "Auto"sv, // cs
        "Auto"sv, // ro
        "Auto"sv, // hu
    },
    {
        "Auto 3D"sv, // en
        "3D automático"sv, // es
        "3D auto"sv, // fr
        "Авто 3D"sv, // ru
        "3D automatisch"sv, // de
        "3D automático"sv, // pt
        "3D auto"sv, // it
        "Auto 3D"sv, // nl
        "Auto 3D"sv, // nb
        "Auto 3D"sv, // sv
        "Auto 3D"sv, // fi
        "自動3D"sv, // ja
        "자동 3D"sv, // ko
        "Auto 3D"sv, // pl
        "Авто 3D"sv, // uk
        "Otomatik 3B"sv, // tr
        "ثلاثي الأبعاد تلقائيًا"sv, // ar
        "Αυτόματο 3D"sv, // el
        "自动三维"sv, // zh
        "سه‌بعدی خودکار"sv, // fa
        "Ауто 3Д"sv, // sr
        "Auto 3D"sv, // cs
        "3D automat"sv, // ro
        "Auto 3D"sv, // hu
    },
    {
        "Auto route"sv, // en
        "Ruta auto."sv, // es
        "Route auto"sv, // fr
        "Автомаршрут"sv, // ru
        "Autoroute"sv, // de
        "Rota auto."sv, // pt
        "Rotta auto"sv, // it
        "Autoroute"sv, // nl
        "Autorute"sv, // nb
        "Autorutt"sv, // sv
        "Autoreitti"sv, // fi
        "自動航路"sv, // ja
        "자동 항로"sv, // ko
        "Auto trasa"sv, // pl
        "Автомаршрут"sv, // uk
        "Oto rota"sv, // tr
        "مسار آلي"sv, // ar
        "Αυτόματη"sv, // el
        "自动规划"sv, // zh
        "مسیر خودکار"sv, // fa
        "Ауто рута"sv, // sr
        "Auto trasa"sv, // cs
        "Rută automată"sv, // ro
        "Automatikus"sv, // hu
    },
    {
        "Available"sv, // en
        "Disponible"sv, // es
        "Disponible"sv, // fr
        "Доступно"sv, // ru
        "Verfügbar"sv, // de
        "Disponível"sv, // pt
        "Disponibile"sv, // it
        "Beschikbaar"sv, // nl
        "Tilgjengelig"sv, // nb
        "Tillgänglig"sv, // sv
        "Saatavilla"sv, // fi
        "利用可能"sv, // ja
        "사용 가능"sv, // ko
        "Dostępna"sv, // pl
        "Доступно"sv, // uk
        "Kullanılabilir"sv, // tr
        "متاح"sv, // ar
        "Διαθέσιμο"sv, // el
        "可用"sv, // zh
        "در دسترس"sv, // fa
        "Доступно"sv, // sr
        "Dostupné"sv, // cs
        "Disponibil"sv, // ro
        "Elérhető"sv, // hu
    },
    {
        "Avoid locks"sv, // en
        "Evitar esclusas"sv, // es
        "Éviter écluses"sv, // fr
        "Без шлюзов"sv, // ru
        "Ohne Schleusen"sv, // de
        "Evitar eclusas"sv, // pt
        "Evita chiuse"sv, // it
        "Geen sluizen"sv, // nl
        "Unngå sluser"sv, // nb
        "Utan slussar"sv, // sv
        "Vältä sulkuja"sv, // fi
        "閘門を避ける"sv, // ja
        "갑문 회피"sv, // ko
        "Bez śluz"sv, // pl
        "Без шлюзів"sv, // uk
        "Havuzsuz"sv, // tr
        "تجنب الأهوسة"sv, // ar
        "Χωρίς θυροφράγματα"sv, // el
        "避开船闸"sv, // zh
        "بدون قفل"sv, // fa
        "Без преводница"sv, // sr
        "Bez komor"sv, // cs
        "Fără ecluze"sv, // ro
        "Zsilip nélkül"sv, // hu
    },
    {
        "Avoid openings"sv, // en
        "Sin aperturas"sv, // es
        "Éviter ponts mobiles"sv, // fr
        "Без разводки"sv, // ru
        "Ohne Öffnung"sv, // de
        "Sem aberturas"sv, // pt
        "Evita aperture"sv, // it
        "Geen brugopening"sv, // nl
        "Unngå åpning"sv, // nb
        "Utan öppning"sv, // sv
        "Vältä avauksia"sv, // fi
        "開閉橋を避ける"sv, // ja
        "개폐교 회피"sv, // ko
        "Bez otwierania"sv, // pl
        "Без розведення"sv, // uk
        "Açılır köprü yok"sv, // tr
        "تجنب الفتح"sv, // ar
        "Χωρίς άνοιγμα"sv, // el
        "避开开桥"sv, // zh
        "بدون باز شدن پل"sv, // fa
        "Без отварања"sv, // sr
        "Bez otevírání"sv, // cs
        "Fără deschideri"sv, // ro
        "Nyitás nélkül"sv, // hu
    },
    {
        "Back"sv, // en
        "Atrás"sv, // es
        "Retour"sv, // fr
        "Назад"sv, // ru
        "Zurück"sv, // de
        "Voltar"sv, // pt
        "Indietro"sv, // it
        "Terug"sv, // nl
        "Tilbake"sv, // nb
        "Bakåt"sv, // sv
        "Takaisin"sv, // fi
        "戻る"sv, // ja
        "이전"sv, // ko
        "Wstecz"sv, // pl
        "Назад"sv, // uk
        "Geri"sv, // tr
        "رجوع"sv, // ar
        "Πίσω"sv, // el
        "返回"sv, // zh
        "بازگشت"sv, // fa
        "Назад"sv, // sr
        "Zpět"sv, // cs
        "Înapoi"sv, // ro
        "Vissza"sv, // hu
    },
    {
        "Balanced"sv, // en
        "Equilibrada"sv, // es
        "Équilibrée"sv, // fr
        "Баланс"sv, // ru
        "Ausgewogen"sv, // de
        "Equilibrada"sv, // pt
        "Bilanciata"sv, // it
        "Gebalanceerd"sv, // nl
        "Balansert"sv, // nb
        "Balanserad"sv, // sv
        "Tasapaino"sv, // fi
        "標準"sv, // ja
        "균형"sv, // ko
        "Zrównoważona"sv, // pl
        "Баланс"sv, // uk
        "Dengeli"sv, // tr
        "متوازن"sv, // ar
        "Ισορροπία"sv, // el
        "均衡"sv, // zh
        "متعادل"sv, // fa
        "Уравнотежено"sv, // sr
        "Vyvážená"sv, // cs
        "Echilibrată"sv, // ro
        "Kiegyensúlyozott"sv, // hu
    },
    {
        "Band"sv, // en
        "Banda"sv, // es
        "Bande"sv, // fr
        "Уровень"sv, // ru
        "Stufe"sv, // de
        "Faixa"sv, // pt
        "Fascia"sv, // it
        "Band"sv, // nl
        "Bånd"sv, // nb
        "Band"sv, // sv
        "Taso"sv, // fi
        "バンド"sv, // ja
        "단계"sv, // ko
        "Pasmo"sv, // pl
        "Рівень"sv, // uk
        "Bant"sv, // tr
        "نطاق"sv, // ar
        "Ζώνη"sv, // el
        "级别"sv, // zh
        "باند"sv, // fa
        "Појас"sv, // sr
        "Pásmo"sv, // cs
        "Bandă"sv, // ro
        "Sáv"sv, // hu
    },
    {
        "Basemap check failed. Go back to repair or retry."sv, // en
        "Fallo del mapa. Vuelve o reintenta."sv, // es
        "Échec du contrôle du fond. Revenez pour réparer ou réessayez."sv, // fr
        "Ошибка проверки карты мира. Повторите или вернитесь для восстановления."sv, // ru
        "Kartenfehler. Zurück oder erneut versuchen."sv, // de
        "Falha no mapa mundial. Volte para reparar ou tente de novo."sv, // pt
        "Carta base non verificata. Torna a ripararla o riprova."sv, // it
        "Controle wereldkaart mislukt. Ga terug voor herstel of probeer opnieuw."sv, // nl
        "Feil på verdenskartet. Gå tilbake for å reparere eller prøv igjen."sv, // nb
        "Fel på världskartan. Gå tillbaka för att reparera eller försök igen."sv, // sv
        "Maailmankartan tarkistus epäonnistui. Palaa korjaamaan tai yritä uudelleen."sv, // fi
        "基本図を確認できません。戻って修復するか再試行してください。"sv, // ja
        "기본 지도 확인 실패. 돌아가서 복구하거나 다시 시도하세요."sv, // ko
        "Błąd mapy świata. Wróć do naprawy lub spróbuj ponownie."sv, // pl
        "Помилка карти світу. Поверніться для відновлення або повторіть."sv, // uk
        "Dünya haritası doğrulanamadı. Onarıma dönün veya yeniden deneyin."sv, // tr
        "تعذر فحص خريطة العالم. ارجع للإصلاح أو أعد المحاولة."sv, // ar
        "Σφάλμα χάρτη. Επιστρέψτε για επισκευή ή δοκιμάστε ξανά."sv, // el
        "底图检查失败。请返回修复或重试。"sv, // zh
        "بررسی نقشه جهان ناموفق بود. برای ترمیم برگردید یا دوباره تلاش کنید."sv, // fa
        "Грешка карте света. Вратите се на поправку или покушајте поново."sv, // sr
        "Kontrola mapy selhala. Vraťte se k opravě nebo to zkuste znovu."sv, // cs
        "Eroare la harta lumii. Reveniți pentru reparare sau reîncercați."sv, // ro
        "Hibás világtérkép. Lépjen vissza a javításhoz vagy próbálja újra."sv, // hu
    },
    {
        "Basemap coastline"sv, // en
        "Costa del mapa base"sv, // es
        "Côte du fond de carte"sv, // fr
        "Берег базовой карты"sv, // ru
        "Basiskarte Küste"sv, // de
        "Costa do mapa base"sv, // pt
        "Costa di base"sv, // it
        "Basiskaart kust"sv, // nl
        "Grunnkart kyst"sv, // nb
        "Baskarta kust"sv, // sv
        "Pohjakartan ranta"sv, // fi
        "基本図の海岸線"sv, // ja
        "기본도 해안선"sv, // ko
        "Brzeg podkładu"sv, // pl
        "Берег базової карти"sv, // uk
        "Altlık kıyı"sv, // tr
        "ساحل الخريطة الأساسية"sv, // ar
        "Ακτή υποβάθρου"sv, // el
        "底图海岸线"sv, // zh
        "ساحل نقشه پایه"sv, // fa
        "Обала подлоге"sv, // sr
        "Pobřeží podkladu"sv, // cs
        "Coastă hartă de bază"sv, // ro
        "Alaptérkép partvonala"sv, // hu
    },
    {
        "Basemap land"sv, // en
        "Tierra del mapa base"sv, // es
        "Terre du fond de carte"sv, // fr
        "Суша базовой карты"sv, // ru
        "Basiskarte Land"sv, // de
        "Terra do mapa base"sv, // pt
        "Terra di base"sv, // it
        "Basiskaart land"sv, // nl
        "Grunnkart land"sv, // nb
        "Baskarta land"sv, // sv
        "Pohjakartan maa"sv, // fi
        "基本図の陸地"sv, // ja
        "기본도 육지"sv, // ko
        "Ląd podkładu"sv, // pl
        "Суша базової карти"sv, // uk
        "Altlık kara"sv, // tr
        "يابسة الخريطة الأساسية"sv, // ar
        "Ξηρά υποβάθρου"sv, // el
        "底图陆地"sv, // zh
        "خشکی نقشه پایه"sv, // fa
        "Копно подлоге"sv, // sr
        "Pevnina podkladu"sv, // cs
        "Uscat hartă de bază"sv, // ro
        "Alaptérkép szárazföldje"sv, // hu
    },
    {
        "Basemap water"sv, // en
        "Agua del mapa base"sv, // es
        "Eau du fond de carte"sv, // fr
        "Вода базовой карты"sv, // ru
        "Basiskarte Wasser"sv, // de
        "Água do mapa base"sv, // pt
        "Acqua di base"sv, // it
        "Basiskaart water"sv, // nl
        "Grunnkart vann"sv, // nb
        "Baskarta vatten"sv, // sv
        "Pohjakartan vesi"sv, // fi
        "基本図の水域"sv, // ja
        "기본도 수역"sv, // ko
        "Wody podkładu"sv, // pl
        "Вода базової карти"sv, // uk
        "Altlık su"sv, // tr
        "مياه الخريطة الأساسية"sv, // ar
        "Νερό υποβάθρου"sv, // el
        "底图水域"sv, // zh
        "آب نقشه پایه"sv, // fa
        "Вода подлоге"sv, // sr
        "Voda podkladu"sv, // cs
        "Apă hartă de bază"sv, // ro
        "Alaptérkép vizei"sv, // hu
    },
    {
        "Beam"sv, // en
        "Manga"sv, // es
        "Largeur"sv, // fr
        "Ширина"sv, // ru
        "Breite"sv, // de
        "Boca"sv, // pt
        "Larghezza"sv, // it
        "Breedte"sv, // nl
        "Bredde"sv, // nb
        "Bredd"sv, // sv
        "Leveys"sv, // fi
        "船幅"sv, // ja
        "폭"sv, // ko
        "Szerokość"sv, // pl
        "Ширина"sv, // uk
        "En"sv, // tr
        "العرض"sv, // ar
        "Πλάτος"sv, // el
        "船宽"sv, // zh
        "عرض"sv, // fa
        "Ширина"sv, // sr
        "Šířka"sv, // cs
        "Lățime"sv, // ro
        "Szélesség"sv, // hu
    },
    {
        "Below waterline"sv, // en
        "Bajo la línea de flotación"sv, // es
        "Sous la flottaison"sv, // fr
        "Ниже ватерлинии"sv, // ru
        "Unter der Wasserlinie"sv, // de
        "Abaixo da linha de água"sv, // pt
        "Sotto la linea di galleggiamento"sv, // it
        "Onder de waterlijn"sv, // nl
        "Under vannlinjen"sv, // nb
        "Under vattenlinjen"sv, // sv
        "Vesilinjan alapuolella"sv, // fi
        "水線より下"sv, // ja
        "수면 아래"sv, // ko
        "Poniżej linii wodnej"sv, // pl
        "Нижче ватерлінії"sv, // uk
        "Su hattının altında"sv, // tr
        "تحت خط الماء"sv, // ar
        "Κάτω από την ίσαλο"sv, // el
        "水线以下"sv, // zh
        "زیر خط آب"sv, // fa
        "Испод водене линије"sv, // sr
        "Pod čarou ponoru"sv, // cs
        "Sub linia de plutire"sv, // ro
        "Vízvonal alatt"sv, // hu
    },
    {
        "Blocked"sv, // en
        "Bloqueada"sv, // es
        "Bloquée"sv, // fr
        "Преграда"sv, // ru
        "Gesperrt"sv, // de
        "Bloqueada"sv, // pt
        "Bloccata"sv, // it
        "Geblokkeerd"sv, // nl
        "Sperret"sv, // nb
        "Blockerad"sv, // sv
        "Estetty"sv, // fi
        "通航不可"sv, // ja
        "통과 불가"sv, // ko
        "Blokada"sv, // pl
        "Заблоковано"sv, // uk
        "Engelli"sv, // tr
        "محظور"sv, // ar
        "Αποκλεισμός"sv, // el
        "受阻"sv, // zh
        "مسدود"sv, // fa
        "Блокирано"sv, // sr
        "Blokováno"sv, // cs
        "Blocată"sv, // ro
        "Akadály"sv, // hu
    },
    {
        "Boat"sv, // en
        "Barco"sv, // es
        "Bateau"sv, // fr
        "Судно"sv, // ru
        "Boot"sv, // de
        "Barco"sv, // pt
        "Barca"sv, // it
        "Boot"sv, // nl
        "Båt"sv, // nb
        "Båt"sv, // sv
        "Vene"sv, // fi
        "船"sv, // ja
        "선박"sv, // ko
        "Łódź"sv, // pl
        "Судно"sv, // uk
        "Tekne"sv, // tr
        "القارب"sv, // ar
        "Σκάφος"sv, // el
        "船舶"sv, // zh
        "قایق"sv, // fa
        "Чамац"sv, // sr
        "Loď"sv, // cs
        "Barcă"sv, // ro
        "Hajó"sv, // hu
    },
    {
        "Boat draft"sv, // en
        "Calado"sv, // es
        "Tirant d’eau"sv, // fr
        "Осадка"sv, // ru
        "Tiefgang"sv, // de
        "Calado"sv, // pt
        "Pescaggio"sv, // it
        "Diepgang"sv, // nl
        "Dypgående"sv, // nb
        "Djupgående"sv, // sv
        "Syväys"sv, // fi
        "喫水"sv, // ja
        "흘수"sv, // ko
        "Zanurzenie"sv, // pl
        "Осадка"sv, // uk
        "Su çekimi"sv, // tr
        "الغاطس"sv, // ar
        "Βύθισμα"sv, // el
        "吃水"sv, // zh
        "آبخور"sv, // fa
        "Газ"sv, // sr
        "Ponor"sv, // cs
        "Pescaj"sv, // ro
        "Merülés"sv, // hu
    },
    {
        "Boat name"sv, // en
        "Nombre del barco"sv, // es
        "Nom du bateau"sv, // fr
        "Название судна"sv, // ru
        "Bootsname"sv, // de
        "Nome da embarcação"sv, // pt
        "Nome barca"sv, // it
        "Bootnaam"sv, // nl
        "Båtnavn"sv, // nb
        "Båtnamn"sv, // sv
        "Veneen nimi"sv, // fi
        "船名"sv, // ja
        "선박명"sv, // ko
        "Nazwa łodzi"sv, // pl
        "Назва судна"sv, // uk
        "Tekne adı"sv, // tr
        "اسم القارب"sv, // ar
        "Όνομα σκάφους"sv, // el
        "船名"sv, // zh
        "نام قایق"sv, // fa
        "Назив пловила"sv, // sr
        "Název lodi"sv, // cs
        "Numele bărcii"sv, // ro
        "Hajónév"sv, // hu
    },
    {
        "Boat type"sv, // en
        "Tipo de barco"sv, // es
        "Type de bateau"sv, // fr
        "Тип судна"sv, // ru
        "Bootstyp"sv, // de
        "Tipo de embarcação"sv, // pt
        "Tipo di barca"sv, // it
        "Boottype"sv, // nl
        "Båttype"sv, // nb
        "Båttyp"sv, // sv
        "Venetyyppi"sv, // fi
        "船の種類"sv, // ja
        "선박 종류"sv, // ko
        "Typ łodzi"sv, // pl
        "Тип судна"sv, // uk
        "Tekne türü"sv, // tr
        "نوع القارب"sv, // ar
        "Τύπος σκάφους"sv, // el
        "船舶类型"sv, // zh
        "نوع قایق"sv, // fa
        "Тип пловила"sv, // sr
        "Typ lodi"sv, // cs
        "Tip de barcă"sv, // ro
        "Hajótípus"sv, // hu
    },
    {
        "Bow"sv, // en
        "Proa"sv, // es
        "Étrave"sv, // fr
        "Нос"sv, // ru
        "Bug"sv, // de
        "Proa"sv, // pt
        "Prua"sv, // it
        "Boeg"sv, // nl
        "Baug"sv, // nb
        "För"sv, // sv
        "Keula"sv, // fi
        "船首"sv, // ja
        "선수"sv, // ko
        "Dziób"sv, // pl
        "Ніс"sv, // uk
        "Baş"sv, // tr
        "مقدمة"sv, // ar
        "Πλώρη"sv, // el
        "船首"sv, // zh
        "سینه"sv, // fa
        "Прамац"sv, // sr
        "Příď"sv, // cs
        "Prova"sv, // ro
        "Orr"sv, // hu
    },
    {
        "Brazil raster"sv, // en
        "Brasil ráster"sv, // es
        "Brésil raster"sv, // fr
        "Бразилия, растр"sv, // ru
        "Brasilien Raster"sv, // de
        "Brasil raster"sv, // pt
        "Brasile raster"sv, // it
        "Brazilië raster"sv, // nl
        "Brasil raster"sv, // nb
        "Brasilien raster"sv, // sv
        "Brasilia rasteri"sv, // fi
        "ブラジルラスター"sv, // ja
        "브라질 래스터"sv, // ko
        "Brazylia raster"sv, // pl
        "Бразилія растр"sv, // uk
        "Brezilya raster"sv, // tr
        "البرازيل النقطية"sv, // ar
        "Βραζιλία ράστερ"sv, // el
        "巴西栅格"sv, // zh
        "برزیل شطرنجی"sv, // fa
        "Бразил растер"sv, // sr
        "Brazílie rastr"sv, // cs
        "Brazilia raster"sv, // ro
        "Brazília raszter"sv, // hu
    },
    {
        "Browse catalogue"sv, // en
        "Ver catálogo"sv, // es
        "Parcourir le catalogue"sv, // fr
        "Открыть каталог"sv, // ru
        "Katalog öffnen"sv, // de
        "Ver catálogo"sv, // pt
        "Sfoglia catalogo"sv, // it
        "Catalogus bekijken"sv, // nl
        "Se katalogen"sv, // nb
        "Bläddra i katalogen"sv, // sv
        "Selaa luetteloa"sv, // fi
        "カタログを見る"sv, // ja
        "목록 보기"sv, // ko
        "Przeglądaj katalog"sv, // pl
        "Переглянути каталог"sv, // uk
        "Kataloğa göz at"sv, // tr
        "تصفح الفهرس"sv, // ar
        "Περιήγηση στον κατάλογο"sv, // el
        "浏览目录"sv, // zh
        "مرور فهرست"sv, // fa
        "Преглед каталога"sv, // sr
        "Procházet katalog"sv, // cs
        "Vezi catalogul"sv, // ro
        "Katalógus böngészése"sv, // hu
    },
    {
        "Bundled coastline"sv, // en
        "Costa incluida"sv, // es
        "Côte intégrée"sv, // fr
        "Встроенная береговая линия"sv, // ru
        "Integrierte Küste"sv, // de
        "Costa incluída"sv, // pt
        "Costa integrata"sv, // it
        "Ingebouwde kustlijn"sv, // nl
        "Innebygd kyst"sv, // nb
        "Inbyggd kust"sv, // sv
        "Sisäinen rantaviiva"sv, // fi
        "内蔵海岸線"sv, // ja
        "내장 해안선"sv, // ko
        "Wbudowany brzeg"sv, // pl
        "Вбудоване узбережжя"sv, // uk
        "Yerleşik kıyı"sv, // tr
        "الساحل المدمج"sv, // ar
        "Ενσωματωμένη ακτή"sv, // el
        "内置海岸线"sv, // zh
        "ساحل داخلی نقشه"sv, // fa
        "Уграђена обала"sv, // sr
        "Vestavěné pobřeží"sv, // cs
        "Coastă inclusă"sv, // ro
        "Beépített partvonal"sv, // hu
    },
    {
        "Buoys and lighthouses"sv, // en
        "Boyas y faros"sv, // es
        "Bouées et phares"sv, // fr
        "Буи и маяки"sv, // ru
        "Tonnen und Leuchttürme"sv, // de
        "Boias e faróis"sv, // pt
        "Boe e fari"sv, // it
        "Boeien en vuurtorens"sv, // nl
        "Bøyer og fyrtårn"sv, // nb
        "Bojar och fyrar"sv, // sv
        "Poijut ja majakat"sv, // fi
        "ブイと灯台"sv, // ja
        "부표와 등대"sv, // ko
        "Boje i latarnie morskie"sv, // pl
        "Буї та маяки"sv, // uk
        "Şamandıralar ve deniz fenerleri"sv, // tr
        "العوامات والمنارات"sv, // ar
        "Σημαντήρες και φάροι"sv, // el
        "浮标和灯塔"sv, // zh
        "بویه‌ها و فانوس‌های دریایی"sv, // fa
        "Плутаче и светионици"sv, // sr
        "Bóje a majáky"sv, // cs
        "Geamanduri și faruri"sv, // ro
        "Bóják és világítótornyok"sv, // hu
    },
    {
        "Button size"sv, // en
        "Tamaño de botones"sv, // es
        "Taille des boutons"sv, // fr
        "Размер кнопок"sv, // ru
        "Größe der Tasten"sv, // de
        "Tamanho dos botões"sv, // pt
        "Dimensione pulsanti"sv, // it
        "Knopgrootte"sv, // nl
        "Knappstørrelse"sv, // nb
        "Knappstorlek"sv, // sv
        "Painikkeiden koko"sv, // fi
        "ボタンの大きさ"sv, // ja
        "버튼 크기"sv, // ko
        "Rozmiar przycisków"sv, // pl
        "Розмір кнопок"sv, // uk
        "Düğme boyutu"sv, // tr
        "حجم الأزرار"sv, // ar
        "Μέγεθος κουμπιών"sv, // el
        "按钮大小"sv, // zh
        "اندازه دکمه‌ها"sv, // fa
        "Величина дугмади"sv, // sr
        "Velikost tlačítek"sv, // cs
        "Mărimea butoanelor"sv, // ro
        "Gombok mérete"sv, // hu
    },
    {
        "Cache over quota"sv, // en
        "Caché por encima de la cuota"sv, // es
        "Quota de cache dépassé"sv, // fr
        "Превышен лимит кэша"sv, // ru
        "Cachelimit überschritten"sv, // de
        "Cota de cache excedida"sv, // pt
        "Quota cache superata"sv, // it
        "Cachelimiet overschreden"sv, // nl
        "Lagringskvote overskredet"sv, // nb
        "Cachekvot överskriden"sv, // sv
        "Välimuistiraja ylittyi"sv, // fi
        "キャッシュ上限超過"sv, // ja
        "캐시 한도 초과"sv, // ko
        "Przekroczono limit pamięci podręcznej"sv, // pl
        "Перевищено квоту кешу"sv, // uk
        "Önbellek kotası aşıldı"sv, // tr
        "تجاوز سعة التخزين المؤقت"sv, // ar
        "Υπέρβαση ορίου προσωρινής μνήμης"sv, // el
        "缓存超出配额"sv, // zh
        "عبور از سهمیه حافظه پنهان"sv, // fa
        "Прекорачена квота кеша"sv, // sr
        "Překročena kvóta mezipaměti"sv, // cs
        "Cotă cache depășită"sv, // ro
        "Gyorsítótárkvóta túllépve"sv, // hu
    },
    {
        "Caching"sv, // en
        "En caché"sv, // es
        "Mise en cache"sv, // fr
        "Кэширование"sv, // ru
        "Zwischenspeichern"sv, // de
        "Em cache"sv, // pt
        "In cache"sv, // it
        "Opslaan"sv, // nl
        "Mellomlagring"sv, // nb
        "Mellanlagring"sv, // sv
        "Välimuisti"sv, // fi
        "キャッシュ中"sv, // ja
        "캐싱 중"sv, // ko
        "Buforowanie"sv, // pl
        "Кешування"sv, // uk
        "Önbellekleme"sv, // tr
        "تخزين مؤقت"sv, // ar
        "Αποθήκευση"sv, // el
        "缓存中"sv, // zh
        "ذخیره موقت"sv, // fa
        "Кеширање"sv, // sr
        "Ukládání"sv, // cs
        "Memorare"sv, // ro
        "Gyorsítótárazás"sv, // hu
    },
    {
        "Cancel"sv, // en
        "Cancelar"sv, // es
        "Annuler"sv, // fr
        "Отмена"sv, // ru
        "Abbrechen"sv, // de
        "Cancelar"sv, // pt
        "Annulla"sv, // it
        "Annuleren"sv, // nl
        "Avbryt"sv, // nb
        "Avbryt"sv, // sv
        "Peruuta"sv, // fi
        "キャンセル"sv, // ja
        "취소"sv, // ko
        "Anuluj"sv, // pl
        "Скасувати"sv, // uk
        "İptal"sv, // tr
        "إلغاء"sv, // ar
        "Άκυρο"sv, // el
        "取消"sv, // zh
        "لغو"sv, // fa
        "Откажи"sv, // sr
        "Zrušit"sv, // cs
        "Anulare"sv, // ro
        "Mégse"sv, // hu
    },
    {
        "Cancelled"sv, // en
        "Cancelado"sv, // es
        "Annulé"sv, // fr
        "Отменено"sv, // ru
        "Abgebrochen"sv, // de
        "Cancelado"sv, // pt
        "Annullato"sv, // it
        "Geannuleerd"sv, // nl
        "Avbrutt"sv, // nb
        "Avbrutet"sv, // sv
        "Peruutettu"sv, // fi
        "キャンセル済み"sv, // ja
        "취소됨"sv, // ko
        "Anulowano"sv, // pl
        "Скасовано"sv, // uk
        "İptal edildi"sv, // tr
        "أُلغي"sv, // ar
        "Ακυρώθηκε"sv, // el
        "已取消"sv, // zh
        "لغو شد"sv, // fa
        "Отказано"sv, // sr
        "Zrušeno"sv, // cs
        "Anulat"sv, // ro
        "Megszakítva"sv, // hu
    },
    {
        "Cancelled. Retry to reuse saved data."sv, // en
        "Cancelado. Reintenta para continuar."sv, // es
        "Annulé. Réessayez pour réutiliser les données."sv, // fr
        "Отменено. При повторе используем сохранённые данные."sv, // ru
        "Abgebrochen. Zum Fortsetzen erneut versuchen."sv, // de
        "Cancelado. Tente de novo para usar dados salvos."sv, // pt
        "Annullato. Riprova per riusare i dati salvati."sv, // it
        "Geannuleerd. Probeer opnieuw met de bewaarde gegevens."sv, // nl
        "Avbrutt. Prøv igjen med lagrede data."sv, // nb
        "Avbrutet. Försök igen för att använda sparade data."sv, // sv
        "Peruttu. Yritä uudelleen tallennetuilla tiedoilla."sv, // fi
        "中止しました。再試行すると保存済みデータを使います。"sv, // ja
        "취소되었습니다. 다시 시도하면 저장된 데이터를 사용합니다."sv, // ko
        "Anulowano. Spróbuj ponownie z zapisanymi danymi."sv, // pl
        "Скасовано. Повторіть зі збереженими даними."sv, // uk
        "İptal edildi. Kayıtlı verilerle tekrar deneyin."sv, // tr
        "أُلغي. أعد المحاولة لاستخدام البيانات المحفوظة."sv, // ar
        "Ακυρώθηκε. Δοκιμάστε ξανά με τα αποθηκευμένα δεδομένα."sv, // el
        "已取消。重试将使用已保存的数据。"sv, // zh
        "لغو شد. دوباره با داده‌های ذخیره‌شده تلاش کنید."sv, // fa
        "Отказано. Покушајте поново са сачуваним подацима."sv, // sr
        "Zrušeno. Opakováním využijete uložená data."sv, // cs
        "Anulat. Reîncercați cu datele salvate."sv, // ro
        "Megszakítva. Próbálja újra a mentett adatokkal."sv, // hu
    },
    {
        "Cannot read this folder"sv, // en
        "No se puede leer esta carpeta"sv, // es
        "Dossier illisible"sv, // fr
        "Не удалось открыть папку"sv, // ru
        "Ordner nicht lesbar"sv, // de
        "Não foi possível ler a pasta"sv, // pt
        "Cartella illeggibile"sv, // it
        "Kan map niet lezen"sv, // nl
        "Kan ikke lese mappen"sv, // nb
        "Kan inte läsa mappen"sv, // sv
        "Kansiota ei voi lukea"sv, // fi
        "フォルダーを読み込めません"sv, // ja
        "폴더를 읽을 수 없습니다"sv, // ko
        "Nie można odczytać folderu"sv, // pl
        "Не вдалося прочитати теку"sv, // uk
        "Klasör okunamıyor"sv, // tr
        "تعذرت قراءة المجلد"sv, // ar
        "Αδυναμία ανάγνωσης φακέλου"sv, // el
        "无法读取此文件夹"sv, // zh
        "پوشه خوانده نمی‌شود"sv, // fa
        "Фасцикла није читљива"sv, // sr
        "Složku nelze přečíst"sv, // cs
        "Dosarul nu poate fi citit"sv, // ro
        "A mappa nem olvasható"sv, // hu
    },
    {
        "Catamaran"sv, // en
        "Catamarán"sv, // es
        "Catamaran"sv, // fr
        "Катамаран"sv, // ru
        "Katamaran"sv, // de
        "Catamarã"sv, // pt
        "Catamarano"sv, // it
        "Catamaran"sv, // nl
        "Katamaran"sv, // nb
        "Katamaran"sv, // sv
        "Katamaraani"sv, // fi
        "双胴船"sv, // ja
        "쌍동선"sv, // ko
        "Katamaran"sv, // pl
        "Катамаран"sv, // uk
        "Katamaran"sv, // tr
        "قارب ثنائي الهيكل"sv, // ar
        "Καταμαράν"sv, // el
        "双体船"sv, // zh
        "دوبدنه"sv, // fa
        "Катамаран"sv, // sr
        "Katamarán"sv, // cs
        "Catamaran"sv, // ro
        "Katamarán"sv, // hu
    },
    {
        "Center"sv, // en
        "Centro"sv, // es
        "Centre"sv, // fr
        "Центр"sv, // ru
        "Mitte"sv, // de
        "Centro"sv, // pt
        "Centro"sv, // it
        "Midden"sv, // nl
        "Midtpunkt"sv, // nb
        "Mittpunkt"sv, // sv
        "Keskipiste"sv, // fi
        "中心"sv, // ja
        "중심"sv, // ko
        "Środek"sv, // pl
        "Центр"sv, // uk
        "Merkez"sv, // tr
        "المركز"sv, // ar
        "Κέντρο"sv, // el
        "中心"sv, // zh
        "مرکز"sv, // fa
        "Центар"sv, // sr
        "Střed"sv, // cs
        "Centru"sv, // ro
        "Közép"sv, // hu
    },
    {
        "Center chart"sv, // en
        "Carta central"sv, // es
        "Carte centrale"sv, // fr
        "Карта в центре"sv, // ru
        "Karte in der Mitte"sv, // de
        "Carta central"sv, // pt
        "Carta centrale"sv, // it
        "Centrale kaart"sv, // nl
        "Kart i midten"sv, // nb
        "Centralt kort"sv, // sv
        "Keskikartta"sv, // fi
        "中央の海図"sv, // ja
        "중앙 해도"sv, // ko
        "Mapa centralna"sv, // pl
        "Карта в центрі"sv, // uk
        "Merkez harita"sv, // tr
        "خريطة المركز"sv, // ar
        "Κεντρικός χάρτης"sv, // el
        "中心海图"sv, // zh
        "نقشه مرکزی"sv, // fa
        "Средишња карта"sv, // sr
        "Mapa ve středu"sv, // cs
        "Hartă centrală"sv, // ro
        "Központi térkép"sv, // hu
    },
    {
        "Center cursor"sv, // en
        "Cursor central"sv, // es
        "Curseur central"sv, // fr
        "Центральный курсор"sv, // ru
        "Mittelcursor"sv, // de
        "Cursor central"sv, // pt
        "Cursore centrale"sv, // it
        "Middencursor"sv, // nl
        "Midtmarkør"sv, // nb
        "Mittmarkör"sv, // sv
        "Keskikohdistin"sv, // fi
        "中央カーソル"sv, // ja
        "중앙 커서"sv, // ko
        "Kursor środkowy"sv, // pl
        "Центральний курсор"sv, // uk
        "Orta imleç"sv, // tr
        "المؤشر المركزي"sv, // ar
        "Κεντρικός δείκτης"sv, // el
        "中心光标"sv, // zh
        "نشانگر مرکزی"sv, // fa
        "Средишњи курсор"sv, // sr
        "Středový kurzor"sv, // cs
        "Cursor central"sv, // ro
        "Középső kurzor"sv, // hu
    },
    {
        "Center cursor: moving..."sv, // en
        "Cursor central en movimiento…"sv, // es
        "Curseur central en mouvement…"sv, // fr
        "Курсор перемещается…"sv, // ru
        "Cursor bewegt sich…"sv, // de
        "Cursor central em movimento…"sv, // pt
        "Cursore in movimento…"sv, // it
        "Cursor beweegt…"sv, // nl
        "Markøren beveger seg…"sv, // nb
        "Markören flyttas…"sv, // sv
        "Kohdistin liikkuu…"sv, // fi
        "中央カーソル移動中…"sv, // ja
        "중앙 커서 이동 중…"sv, // ko
        "Kursor w ruchu…"sv, // pl
        "Курсор рухається…"sv, // uk
        "İmleç hareket ediyor…"sv, // tr
        "يتحرك المؤشر المركزي…"sv, // ar
        "Ο δείκτης κινείται…"sv, // el
        "中心光标移动中…"sv, // zh
        "نشانگر در حرکت است…"sv, // fa
        "Курсор се помера…"sv, // sr
        "Kurzor se pohybuje…"sv, // cs
        "Cursor în mișcare…"sv, // ro
        "A kurzor mozog…"sv, // hu
    },
    {
        "Changes take effect with Apply"sv, // en
        "Pulse Aplicar para guardar los cambios"sv, // es
        "Valider avec Appliquer"sv, // fr
        "Для сохранения нажмите «Применить»"sv, // ru
        "Mit Anwenden bestätigen"sv, // de
        "Confirme com Aplicar"sv, // pt
        "Confermare con Applica"sv, // it
        "Bevestig met Toepassen"sv, // nl
        "Bekreft med Bruk"sv, // nb
        "Bekräfta med Tillämpa"sv, // sv
        "Vahvista painamalla Käytä"sv, // fi
        "「適用」で変更を確定"sv, // ja
        "적용을 눌러 변경 사항 확인"sv, // ko
        "Potwierdź przyciskiem Zastosuj"sv, // pl
        "Підтвердьте кнопкою «Застосувати»"sv, // uk
        "Uygula ile onaylayın"sv, // tr
        "اضغط على تطبيق لتأكيد التغييرات"sv, // ar
        "Επιβεβαιώστε με Εφαρμογή"sv, // el
        "点击应用确认更改"sv, // zh
        "با اعمال تأیید کنید"sv, // fa
        "Потврдите дугметом Примени"sv, // sr
        "Potvrďte tlačítkem Použít"sv, // cs
        "Confirmați cu Aplică"sv, // ro
        "Az Alkalmaz gombbal erősítse meg"sv, // hu
    },
    {
        "Chart areas"sv, // en
        "Áreas de carta"sv, // es
        "Zones de carte"sv, // fr
        "Области карт"sv, // ru
        "Kartenflächen"sv, // de
        "Áreas da carta"sv, // pt
        "Aree della carta"sv, // it
        "Kaartvlakken"sv, // nl
        "Kartflater"sv, // nb
        "Kartytor"sv, // sv
        "Kartta-alueet"sv, // fi
        "海図領域"sv, // ja
        "해도 영역"sv, // ko
        "Obszary map"sv, // pl
        "Області карт"sv, // uk
        "Harita alanları"sv, // tr
        "مناطق الخريطة"sv, // ar
        "Περιοχές χάρτη"sv, // el
        "海图区域"sv, // zh
        "مناطق نقشه"sv, // fa
        "Области карте"sv, // sr
        "Plochy mapy"sv, // cs
        "Zone hartă"sv, // ro
        "Térképterületek"sv, // hu
    },
    {
        "Chart coverage"sv, // en
        "Cobertura de cartas"sv, // es
        "Couverture"sv, // fr
        "Покрытие карт"sv, // ru
        "Kartenabdeckung"sv, // de
        "Cobertura"sv, // pt
        "Copertura"sv, // it
        "Kaartdekking"sv, // nl
        "Kartdekning"sv, // nb
        "Karttäckning"sv, // sv
        "Karttakattavuus"sv, // fi
        "海図範囲"sv, // ja
        "해도 범위"sv, // ko
        "Pokrycie map"sv, // pl
        "Покриття карт"sv, // uk
        "Harita kapsamı"sv, // tr
        "تغطية الخرائط"sv, // ar
        "Κάλυψη χαρτών"sv, // el
        "海图覆盖"sv, // zh
        "پوشش نقشه"sv, // fa
        "Покривеност"sv, // sr
        "Pokrytí map"sv, // cs
        "Acoperire hărți"sv, // ro
        "Lefedettség"sv, // hu
    },
    {
        "Chart coverage limited"sv, // en
        "Cobertura limitada"sv, // es
        "Couverture limitée"sv, // fr
        "Покрытие ограничено"sv, // ru
        "Abdeckung begrenzt"sv, // de
        "Cobertura limitada"sv, // pt
        "Copertura limitata"sv, // it
        "Dekking beperkt"sv, // nl
        "Begrenset dekning"sv, // nb
        "Begränsad täckning"sv, // sv
        "Rajallinen kattavuus"sv, // fi
        "海図範囲制限あり"sv, // ja
        "해도 범위 제한"sv, // ko
        "Ograniczone pokrycie"sv, // pl
        "Обмежене покриття"sv, // uk
        "Kapsam sınırlı"sv, // tr
        "التغطية محدودة"sv, // ar
        "Περιορισμένη κάλυψη"sv, // el
        "海图覆盖受限"sv, // zh
        "پوشش محدود"sv, // fa
        "Ограничена покривеност"sv, // sr
        "Omezené pokrytí"sv, // cs
        "Acoperire limitată"sv, // ro
        "Korlátozott lefedettség"sv, // hu
    },
    {
        "Chart data"sv, // en
        "Cartas"sv, // es
        "Cartes"sv, // fr
        "Карты"sv, // ru
        "Kartendaten"sv, // de
        "Cartas"sv, // pt
        "Carte"sv, // it
        "Kaartdata"sv, // nl
        "Kartdata"sv, // nb
        "Kortdata"sv, // sv
        "Kartat"sv, // fi
        "海図情報"sv, // ja
        "해도 자료"sv, // ko
        "Mapy"sv, // pl
        "Карти"sv, // uk
        "Haritalar"sv, // tr
        "الخرائط"sv, // ar
        "Χάρτες"sv, // el
        "海图数据"sv, // zh
        "نقشه‌ها"sv, // fa
        "Карте"sv, // sr
        "Mapy"sv, // cs
        "Hărți"sv, // ro
        "Térképek"sv, // hu
    },
    {
        "Chart depths"sv, // en
        "Profundidades de carta"sv, // es
        "Profondeurs de carte"sv, // fr
        "Глубины карты"sv, // ru
        "Kartentiefen"sv, // de
        "Profundidades da carta"sv, // pt
        "Profondità carta"sv, // it
        "Kaartdiepten"sv, // nl
        "Kartdybder"sv, // nb
        "Kartdjup"sv, // sv
        "Karttasyvyydet"sv, // fi
        "海図水深"sv, // ja
        "해도 수심"sv, // ko
        "Głębokości mapy"sv, // pl
        "Глибини карти"sv, // uk
        "Harita derinlikleri"sv, // tr
        "أعماق الخريطة"sv, // ar
        "Βάθη χάρτη"sv, // el
        "海图水深"sv, // zh
        "عمق‌های نقشه"sv, // fa
        "Дубине карте"sv, // sr
        "Hloubky mapy"sv, // cs
        "Adâncimi hartă"sv, // ro
        "Térképi mélységek"sv, // hu
    },
    {
        "Chart details"sv, // en
        "Detalles de la carta"sv, // es
        "Détails de la carte"sv, // fr
        "Сведения о карте"sv, // ru
        "Kartendetails"sv, // de
        "Detalhes da carta"sv, // pt
        "Dettagli carta"sv, // it
        "Kaartgegevens"sv, // nl
        "Kartdetaljer"sv, // nb
        "Sjökortsdetaljer"sv, // sv
        "Kartan tiedot"sv, // fi
        "海図の詳細"sv, // ja
        "해도 세부 정보"sv, // ko
        "Szczegóły mapy"sv, // pl
        "Відомості про карту"sv, // uk
        "Harita ayrıntıları"sv, // tr
        "تفاصيل الخريطة"sv, // ar
        "Στοιχεία χάρτη"sv, // el
        "海图详情"sv, // zh
        "جزئیات نقشه"sv, // fa
        "Детаљи карте"sv, // sr
        "Podrobnosti mapy"sv, // cs
        "Detalii hartă"sv, // ro
        "Térkép adatai"sv, // hu
    },
    {
        "Chart keys"sv, // en
        "Teclas de cartas"sv, // es
        "Touches de cartes"sv, // fr
        "Клавиши карт"sv, // ru
        "Kartentasten"sv, // de
        "Teclas de cartas"sv, // pt
        "Tasti delle carte"sv, // it
        "Kaarttoetsen"sv, // nl
        "Kartknapper"sv, // nb
        "Kortknappar"sv, // sv
        "Karttanäppäimet"sv, // fi
        "海図キー"sv, // ja
        "해도 키"sv, // ko
        "Klawisze map"sv, // pl
        "Клавіші карт"sv, // uk
        "Harita tuşları"sv, // tr
        "مفاتيح الخرائط"sv, // ar
        "Πλήκτρα χαρτών"sv, // el
        "海图键"sv, // zh
        "کلیدهای نقشه"sv, // fa
        "Тастери карата"sv, // sr
        "Klávesy map"sv, // cs
        "Taste hărți"sv, // ro
        "Térképgombok"sv, // hu
    },
    {
        "Chart loading failed"sv, // en
        "Error al cargar cartas"sv, // es
        "Échec du chargement"sv, // fr
        "Ошибка загрузки карт"sv, // ru
        "Kartenladen fehlgeschlagen"sv, // de
        "Falha ao carregar cartas"sv, // pt
        "Errore caricamento carte"sv, // it
        "Laden mislukt"sv, // nl
        "Kartlasting feilet"sv, // nb
        "Inläsningen misslyckades"sv, // sv
        "Karttojen lataus epäonnistui"sv, // fi
        "海図の読込失敗"sv, // ja
        "해도 로드 실패"sv, // ko
        "Błąd ładowania map"sv, // pl
        "Помилка завантаження"sv, // uk
        "Harita yüklenemedi"sv, // tr
        "فشل تحميل الخرائط"sv, // ar
        "Αποτυχία φόρτωσης"sv, // el
        "海图加载失败"sv, // zh
        "خطای بارگذاری نقشه‌ها"sv, // fa
        "Грешка учитавања"sv, // sr
        "Chyba načítání map"sv, // cs
        "Eroare încărcare hărți"sv, // ro
        "Betöltési hiba"sv, // hu
    },
    {
        "Chart memory"sv, // en
        "Memoria de cartas"sv, // es
        "Mémoire des cartes"sv, // fr
        "Память карт"sv, // ru
        "Kartenspeicher"sv, // de
        "Memória das cartas"sv, // pt
        "Memoria carte"sv, // it
        "Kaartgeheugen"sv, // nl
        "Kartminne"sv, // nb
        "Kartminne"sv, // sv
        "Karttamuisti"sv, // fi
        "海図メモリ"sv, // ja
        "해도 메모리"sv, // ko
        "Pamięć map"sv, // pl
        "Пам’ять карт"sv, // uk
        "Harita belleği"sv, // tr
        "ذاكرة الخرائط"sv, // ar
        "Μνήμη χαρτών"sv, // el
        "海图内存"sv, // zh
        "حافظه نقشه"sv, // fa
        "Меморија карата"sv, // sr
        "Paměť map"sv, // cs
        "Memorie hărți"sv, // ro
        "Térképmemória"sv, // hu
    },
    {
        "Chart packs"sv, // en
        "Paquetes de cartas"sv, // es
        "Lots de cartes"sv, // fr
        "Наборы карт"sv, // ru
        "Kartenpakete"sv, // de
        "Pacotes de cartas"sv, // pt
        "Pacchetti di carte"sv, // it
        "Kaartpakketten"sv, // nl
        "Kartpakker"sv, // nb
        "Kortpaket"sv, // sv
        "Karttapaketit"sv, // fi
        "海図パック"sv, // ja
        "해도 팩"sv, // ko
        "Pakiety map"sv, // pl
        "Набори карт"sv, // uk
        "Harita paketleri"sv, // tr
        "حزم الخرائط"sv, // ar
        "Πακέτα χαρτών"sv, // el
        "海图包"sv, // zh
        "بسته‌های نقشه"sv, // fa
        "Пакети карата"sv, // sr
        "Balíčky map"sv, // cs
        "Pachete de hărți"sv, // ro
        "Térképcsomagok"sv, // hu
    },
    {
        "Chart plane"sv, // en
        "Plano de carta"sv, // es
        "Plan de carte"sv, // fr
        "Плоскость карты"sv, // ru
        "Kartenebene"sv, // de
        "Plano da carta"sv, // pt
        "Piano carta"sv, // it
        "Kaartvlak"sv, // nl
        "Kartplan"sv, // nb
        "Kartplan"sv, // sv
        "Karttataso"sv, // fi
        "海図面"sv, // ja
        "해도 평면"sv, // ko
        "Płaszczyzna mapy"sv, // pl
        "Площина карти"sv, // uk
        "Harita düzlemi"sv, // tr
        "مستوى الخريطة"sv, // ar
        "Επίπεδο χάρτη"sv, // el
        "海图平面"sv, // zh
        "صفحه نقشه"sv, // fa
        "Раван карте"sv, // sr
        "Rovina mapy"sv, // cs
        "Planul hărții"sv, // ro
        "Térképsík"sv, // hu
    },
    {
        "Chart regions"sv, // en
        "Regiones de cartas"sv, // es
        "Zones de cartes"sv, // fr
        "Районы плавания"sv, // ru
        "Kartenregionen"sv, // de
        "Regiões das cartas"sv, // pt
        "Zone delle carte"sv, // it
        "Kaartgebieden"sv, // nl
        "Kartområder"sv, // nb
        "Sjökortsområden"sv, // sv
        "Kartta-alueet"sv, // fi
        "海域"sv, // ja
        "해역"sv, // ko
        "Akweny"sv, // pl
        "Райони плавання"sv, // uk
        "Harita bölgeleri"sv, // tr
        "مناطق الخرائط"sv, // ar
        "Περιοχές χαρτών"sv, // el
        "海区"sv, // zh
        "مناطق نقشه"sv, // fa
        "Подручја карата"sv, // sr
        "Oblasti map"sv, // cs
        "Regiuni cu hărți"sv, // ro
        "Térképrégiók"sv, // hu
    },
    {
        "Chart symbol size"sv, // en
        "Tamaño de símbolos"sv, // es
        "Taille des symboles"sv, // fr
        "Размер знаков карты"sv, // ru
        "Größe der Kartensymbole"sv, // de
        "Tamanho dos símbolos"sv, // pt
        "Dimensione simboli"sv, // it
        "Grootte kaartsymbolen"sv, // nl
        "Størrelse på kartsymboler"sv, // nb
        "Storlek på kartsymboler"sv, // sv
        "Karttamerkkien koko"sv, // fi
        "海図記号の大きさ"sv, // ja
        "해도 기호 크기"sv, // ko
        "Rozmiar symboli"sv, // pl
        "Розмір знаків карти"sv, // uk
        "Harita simgesi boyutu"sv, // tr
        "حجم رموز الخريطة"sv, // ar
        "Μέγεθος συμβόλων"sv, // el
        "海图符号大小"sv, // zh
        "اندازه نمادهای نقشه"sv, // fa
        "Величина симбола карте"sv, // sr
        "Velikost značek mapy"sv, // cs
        "Mărimea simbolurilor"sv, // ro
        "Térképjelek mérete"sv, // hu
    },
    {
        "Chart symbols"sv, // en
        "Símbolos"sv, // es
        "Symboles"sv, // fr
        "Условные знаки"sv, // ru
        "Kartensymbole"sv, // de
        "Símbolos"sv, // pt
        "Simboli"sv, // it
        "Kaartsymbolen"sv, // nl
        "Kartsymboler"sv, // nb
        "Kartsymboler"sv, // sv
        "Karttamerkit"sv, // fi
        "海図記号"sv, // ja
        "해도 기호"sv, // ko
        "Symbole"sv, // pl
        "Умовні знаки"sv, // uk
        "Harita simgeleri"sv, // tr
        "رموز الخريطة"sv, // ar
        "Σύμβολα"sv, // el
        "海图符号"sv, // zh
        "نمادهای نقشه"sv, // fa
        "Симболи карте"sv, // sr
        "Značky mapy"sv, // cs
        "Simboluri"sv, // ro
        "Térképjelek"sv, // hu
    },
    {
        "Chart warning"sv, // en
        "Aviso de carta"sv, // es
        "Avertissement carte"sv, // fr
        "Предупреждение карты"sv, // ru
        "Kartenwarnung"sv, // de
        "Aviso da carta"sv, // pt
        "Avviso carta"sv, // it
        "Kaartwaarschuwing"sv, // nl
        "Kartvarsel"sv, // nb
        "Sjökortsvarning"sv, // sv
        "Karttavaroitus"sv, // fi
        "海図の警告"sv, // ja
        "해도 경고"sv, // ko
        "Ostrzeżenie mapy"sv, // pl
        "Попередження карти"sv, // uk
        "Harita uyarısı"sv, // tr
        "تحذير الخريطة"sv, // ar
        "Προειδοποίηση χάρτη"sv, // el
        "海图警告"sv, // zh
        "هشدار نقشه"sv, // fa
        "Упозорење карте"sv, // sr
        "Varování mapy"sv, // cs
        "Avertisment hartă"sv, // ro
        "Térképfigyelmeztetés"sv, // hu
    },
    {
        "Chart ±"sv, // en
        "Carta ±"sv, // es
        "Carte ±"sv, // fr
        "Карта ±"sv, // ru
        "Karte ±"sv, // de
        "Carta ±"sv, // pt
        "Carta ±"sv, // it
        "Kaart ±"sv, // nl
        "Kart ±"sv, // nb
        "Kort ±"sv, // sv
        "Kartta ±"sv, // fi
        "海図 ±"sv, // ja
        "해도 ±"sv, // ko
        "Mapa ±"sv, // pl
        "Карта ±"sv, // uk
        "Harita ±"sv, // tr
        "الخريطة ±"sv, // ar
        "Χάρτης ±"sv, // el
        "海图 ±"sv, // zh
        "نقشه ±"sv, // fa
        "Карта ±"sv, // sr
        "Mapa ±"sv, // cs
        "Hartă ±"sv, // ro
        "Térkép ±"sv, // hu
    },
    {
        "Charts"sv, // en
        "Cartas"sv, // es
        "Cartes"sv, // fr
        "Карты"sv, // ru
        "Karten"sv, // de
        "Cartas"sv, // pt
        "Carte"sv, // it
        "Kaarten"sv, // nl
        "Kart"sv, // nb
        "Sjökort"sv, // sv
        "Kartat"sv, // fi
        "海図"sv, // ja
        "해도"sv, // ko
        "Mapy"sv, // pl
        "Карти"sv, // uk
        "Haritalar"sv, // tr
        "الخرائط"sv, // ar
        "Χάρτες"sv, // el
        "海图"sv, // zh
        "نقشه‌ها"sv, // fa
        "Карте"sv, // sr
        "Mapy"sv, // cs
        "Hărți"sv, // ro
        "Térképek"sv, // hu
    },
    {
        "Charts and storage"sv, // en
        "Cartas y almacenamiento"sv, // es
        "Cartes et stockage"sv, // fr
        "Карты и хранилище"sv, // ru
        "Karten und Speicher"sv, // de
        "Cartas e armazenamento"sv, // pt
        "Carte e memoria"sv, // it
        "Kaarten en opslag"sv, // nl
        "Kart og lagring"sv, // nb
        "Sjökort och lagring"sv, // sv
        "Kartat ja tallennustila"sv, // fi
        "海図とストレージ"sv, // ja
        "해도 및 저장 공간"sv, // ko
        "Mapy i pamięć"sv, // pl
        "Карти та сховище"sv, // uk
        "Haritalar ve depolama"sv, // tr
        "الخرائط والتخزين"sv, // ar
        "Χάρτες και αποθήκευση"sv, // el
        "海图和存储"sv, // zh
        "نقشه‌ها و فضای ذخیره‌سازی"sv, // fa
        "Карте и складиште"sv, // sr
        "Mapy a úložiště"sv, // cs
        "Hărți și stocare"sv, // ro
        "Térképek és tárhely"sv, // hu
    },
    {
        "Charts changed. Go back and reload the catalogue."sv, // en
        "Cartas modificadas. Recarga el catálogo."sv, // es
        "Cartes modifiées. Revenez au catalogue et rechargez-le."sv, // fr
        "Карты изменились. Вернитесь и обновите каталог."sv, // ru
        "Karten geändert. Katalog neu laden."sv, // de
        "As cartas mudaram. Volte e recarregue o catálogo."sv, // pt
        "Carte modificate. Torna indietro e ricarica il catalogo."sv, // it
        "Kaarten gewijzigd. Ga terug en herlaad de catalogus."sv, // nl
        "Kartene er endret. Gå tilbake og last katalogen på nytt."sv, // nb
        "Sjökorten har ändrats. Gå tillbaka och läs in katalogen igen."sv, // sv
        "Kartat muuttuivat. Palaa ja päivitä luettelo."sv, // fi
        "海図が変わりました。戻ってカタログを再読み込みしてください。"sv, // ja
        "해도가 변경되었습니다. 돌아가서 목록을 다시 불러오세요."sv, // ko
        "Mapy się zmieniły. Wróć i odśwież katalog."sv, // pl
        "Карти змінено. Поверніться й оновіть каталог."sv, // uk
        "Haritalar değişti. Geri dönüp kataloğu yenileyin."sv, // tr
        "تغيرت الخرائط. ارجع وحدّث الفهرس."sv, // ar
        "Οι χάρτες άλλαξαν. Επιστρέψτε και ανανεώστε τον κατάλογο."sv, // el
        "海图已更改。请返回并刷新目录。"sv, // zh
        "نقشه‌ها تغییر کردند. برگردید و فهرست را تازه کنید."sv, // fa
        "Карте су измењене. Вратите се и освежите каталог."sv, // sr
        "Mapy se změnily. Vraťte se a obnovte katalog."sv, // cs
        "Hărțile s-au schimbat. Reveniți și reîncărcați catalogul."sv, // ro
        "A térképek változtak. Lépjen vissza és frissítse a katalógust."sv, // hu
    },
    {
        "Charts changed. Retry to review them again."sv, // en
        "Las cartas cambiaron. Vuelve a revisarlas."sv, // es
        "Cartes modifiées. Réessayez pour les revoir."sv, // fr
        "Карты изменились. Повторите проверку."sv, // ru
        "Karten geändert. Erneut prüfen."sv, // de
        "As cartas mudaram. Tente novamente para conferir."sv, // pt
        "Carte modificate. Riprova per ricontrollarle."sv, // it
        "Kaarten gewijzigd. Probeer opnieuw om ze te bekijken."sv, // nl
        "Kartene er endret. Prøv igjen for å se dem."sv, // nb
        "Sjökorten har ändrats. Försök igen för att se dem."sv, // sv
        "Kartat muuttuivat. Tarkista ne uudelleen."sv, // fi
        "海図が変わりました。もう一度確認してください。"sv, // ja
        "해도가 변경되었습니다. 다시 확인하세요."sv, // ko
        "Mapy się zmieniły. Sprawdź je ponownie."sv, // pl
        "Карти змінено. Перевірте їх ще раз."sv, // uk
        "Haritalar değişti. Yeniden kontrol edin."sv, // tr
        "تغيرت الخرائط. راجعها من جديد."sv, // ar
        "Οι χάρτες άλλαξαν. Ελέγξτε τους ξανά."sv, // el
        "海图已更改。请重试并检查。"sv, // zh
        "نقشه‌ها تغییر کردند. دوباره بررسی کنید."sv, // fa
        "Карте су измењене. Проверите их поново."sv, // sr
        "Mapy se změnily. Zkontrolujte je znovu."sv, // cs
        "Hărțile s-au schimbat. Verificați-le din nou."sv, // ro
        "A térképek változtak. Ellenőrizze újra."sv, // hu
    },
    {
        "Charts near this location"sv, // en
        "Cartas de esta zona"sv, // es
        "Cartes à proximité"sv, // fr
        "Карты поблизости"sv, // ru
        "Karten in der Nähe"sv, // de
        "Cartas próximas"sv, // pt
        "Carte nelle vicinanze"sv, // it
        "Kaarten in de buurt"sv, // nl
        "Kart i nærheten"sv, // nb
        "Sjökort i närheten"sv, // sv
        "Lähialueen kartat"sv, // fi
        "周辺の海図"sv, // ja
        "주변 해도"sv, // ko
        "Mapy w pobliżu"sv, // pl
        "Карти поблизу"sv, // uk
        "Yakındaki haritalar"sv, // tr
        "خرائط قريبة"sv, // ar
        "Κοντινοί χάρτες"sv, // el
        "附近的海图"sv, // zh
        "نقشه‌های نزدیک"sv, // fa
        "Карте у близини"sv, // sr
        "Mapy v okolí"sv, // cs
        "Hărți în apropiere"sv, // ro
        "Közeli térképek"sv, // hu
    },
    {
        "Charts off"sv, // en
        "Cartas desactivadas"sv, // es
        "Cartes désactivées"sv, // fr
        "Карты отключены"sv, // ru
        "Karten aus"sv, // de
        "Cartas desligadas"sv, // pt
        "Carte disattivate"sv, // it
        "Kaarten uit"sv, // nl
        "Kart av"sv, // nb
        "Sjökort av"sv, // sv
        "Kartat pois"sv, // fi
        "海図オフ"sv, // ja
        "해도 끔"sv, // ko
        "Mapy wył."sv, // pl
        "Карти вимкнено"sv, // uk
        "Haritalar kapalı"sv, // tr
        "الخرائط مغلقة"sv, // ar
        "Χάρτες εκτός"sv, // el
        "海图关闭"sv, // zh
        "نقشه خاموش"sv, // fa
        "Карте искључене"sv, // sr
        "Mapy vypnuty"sv, // cs
        "Hărți oprite"sv, // ro
        "Térképek ki"sv, // hu
    },
    {
        "Check"sv, // en
        "Verificar"sv, // es
        "Vérifier"sv, // fr
        "Проверить"sv, // ru
        "Prüfen"sv, // de
        "Verificar"sv, // pt
        "Verifica"sv, // it
        "Toets"sv, // nl
        "Sjekk"sv, // nb
        "Kontrollera"sv, // sv
        "Tarkista"sv, // fi
        "確認"sv, // ja
        "확인"sv, // ko
        "Sprawdź"sv, // pl
        "Перевірити"sv, // uk
        "Denetle"sv, // tr
        "تحقق"sv, // ar
        "Έλεγχος"sv, // el
        "检查"sv, // zh
        "بررسی"sv, // fa
        "Провери"sv, // sr
        "Ověřit"sv, // cs
        "Verifică"sv, // ro
        "Ellenőrzés"sv, // hu
    },
    {
        "Check failed"sv, // en
        "Falló la verificación"sv, // es
        "Échec du contrôle"sv, // fr
        "Сбой проверки"sv, // ru
        "Prüfung fehlgeschlagen"sv, // de
        "Falha na verificação"sv, // pt
        "Verifica fallita"sv, // it
        "Controle mislukt"sv, // nl
        "Sjekk feilet"sv, // nb
        "Kontroll misslyckades"sv, // sv
        "Tarkistus epäonnistui"sv, // fi
        "確認失敗"sv, // ja
        "확인 실패"sv, // ko
        "Błąd kontroli"sv, // pl
        "Збій перевірки"sv, // uk
        "Denetim başarısız"sv, // tr
        "فشل التحقق"sv, // ar
        "Αποτυχία ελέγχου"sv, // el
        "检查失败"sv, // zh
        "بررسی ناموفق"sv, // fa
        "Провера неуспешна"sv, // sr
        "Chyba kontroly"sv, // cs
        "Verificare eșuată"sv, // ro
        "Sikertelen ellenőrzés"sv, // hu
    },
    {
        "Check first"sv, // en
        "Verifique primero"sv, // es
        "Vérifiez d’abord"sv, // fr
        "Сначала проверьте"sv, // ru
        "Zuerst prüfen"sv, // de
        "Verifique primeiro"sv, // pt
        "Prima verifica"sv, // it
        "Eerst controleren"sv, // nl
        "Kontroller først"sv, // nb
        "Kontrollera först"sv, // sv
        "Tarkista ensin"sv, // fi
        "先に確認"sv, // ja
        "먼저 확인"sv, // ko
        "Najpierw sprawdź"sv, // pl
        "Спершу перевірте"sv, // uk
        "Önce kontrol edin"sv, // tr
        "تحقق أولاً"sv, // ar
        "Ελέγξτε πρώτα"sv, // el
        "请先检查"sv, // zh
        "ابتدا بررسی کنید"sv, // fa
        "Прво проверите"sv, // sr
        "Nejdříve ověřte"sv, // cs
        "Verificați mai întâi"sv, // ro
        "Előbb ellenőrizze"sv, // hu
    },
    {
        "Check position and passage validity"sv, // en
        "Compruebe la posición y la validez de la ruta"sv, // es
        "Vérifiez la position et la validité du trajet"sv, // fr
        "Проверьте позицию и маршрут"sv, // ru
        "Position und Route prüfen"sv, // de
        "Verifique a posição e a validade da rota"sv, // pt
        "Verifica posizione e validità della rotta"sv, // it
        "Controleer positie en geldigheid van route"sv, // nl
        "Kontroller posisjonen og ruten"sv, // nb
        "Kontrollera position och rutt"sv, // sv
        "Tarkista sijainti ja reitin kelpoisuus"sv, // fi
        "位置と航路の有効性を確認"sv, // ja
        "위치와 항로 유효성 확인"sv, // ko
        "Sprawdź pozycję i ważność trasy"sv, // pl
        "Перевірте позицію та маршрут"sv, // uk
        "Konumu ve rota geçerliliğini kontrol edin"sv, // tr
        "تحقق من الموقع وصلاحية المسار"sv, // ar
        "Ελέγξτε θέση και ισχύ διαδρομής"sv, // el
        "检查位置和航线有效性"sv, // zh
        "موقعیت و اعتبار مسیر را بررسی کنید"sv, // fa
        "Проверите положај и исправност руте"sv, // sr
        "Zkontrolujte polohu a platnost trasy"sv, // cs
        "Verificați poziția și validitatea rutei"sv, // ro
        "Ellenőrizze a helyzetet és az útvonalat"sv, // hu
    },
    {
        "Check the connection and chart folder, then retry."sv, // en
        "Revisa la conexión y la carpeta."sv, // es
        "Vérifiez la connexion et le dossier des cartes, puis réessayez."sv, // fr
        "Проверьте связь и папку с картами и повторите попытку."sv, // ru
        "Verbindung und Ordner prüfen."sv, // de
        "Verifique a conexão e a pasta de cartas e tente de novo."sv, // pt
        "Controlla connessione e cartella delle carte, poi riprova."sv, // it
        "Controleer de verbinding en de kaartmap en probeer opnieuw."sv, // nl
        "Sjekk forbindelsen og kartmappen og prøv igjen."sv, // nb
        "Kontrollera anslutningen och sjökortsmappen och försök igen."sv, // sv
        "Tarkista yhteys ja karttakansio ja yritä uudelleen."sv, // fi
        "接続と海図フォルダーを確認して再試行してください。"sv, // ja
        "연결과 해도 폴더를 확인하고 다시 시도하세요."sv, // ko
        "Sprawdź połączenie i folder map, a następnie spróbuj ponownie."sv, // pl
        "Перевірте з’єднання й теку карт і повторіть."sv, // uk
        "Bağlantıyı ve harita klasörünü kontrol edip tekrar deneyin."sv, // tr
        "تحقق من الاتصال ومجلد الخرائط ثم أعد المحاولة."sv, // ar
        "Ελέγξτε τη σύνδεση και τον φάκελο χαρτών και δοκιμάστε ξανά."sv, // el
        "请检查连接和海图文件夹后重试。"sv, // zh
        "اتصال و پوشه نقشه را بررسی و دوباره تلاش کنید."sv, // fa
        "Проверите везу и фасциклу карата и покушајте поново."sv, // sr
        "Zkontrolujte připojení a složku map a zkuste to znovu."sv, // cs
        "Verificați conexiunea și dosarul hărților și reîncercați."sv, // ro
        "Ellenőrizze a kapcsolatot és a térképmappát, majd próbálja újra."sv, // hu
    },
    {
        "Check the value"sv, // en
        "Revisa el valor"sv, // es
        "Vérifiez la valeur"sv, // fr
        "Проверьте значение"sv, // ru
        "Wert prüfen"sv, // de
        "Confira o valor"sv, // pt
        "Controlla il valore"sv, // it
        "Controleer de waarde"sv, // nl
        "Sjekk verdien"sv, // nb
        "Kontrollera värdet"sv, // sv
        "Tarkista arvo"sv, // fi
        "値を確認してください"sv, // ja
        "값을 확인하세요"sv, // ko
        "Sprawdź wartość"sv, // pl
        "Перевірте значення"sv, // uk
        "Değeri kontrol edin"sv, // tr
        "تحقق من القيمة"sv, // ar
        "Ελέγξτε την τιμή"sv, // el
        "请检查数值"sv, // zh
        "مقدار را بررسی کنید"sv, // fa
        "Проверите вредност"sv, // sr
        "Zkontrolujte hodnotu"sv, // cs
        "Verificați valoarea"sv, // ro
        "Ellenőrizze az értéket"sv, // hu
    },
    {
        "Check your charts"sv, // en
        "Revisa tus cartas"sv, // es
        "Vérifiez vos cartes"sv, // fr
        "Проверьте карты"sv, // ru
        "Karten prüfen"sv, // de
        "Confira suas cartas"sv, // pt
        "Controlla le carte"sv, // it
        "Controleer uw kaarten"sv, // nl
        "Sjekk kartene"sv, // nb
        "Kontrollera sjökorten"sv, // sv
        "Tarkista kartat"sv, // fi
        "海図を確認"sv, // ja
        "해도 확인"sv, // ko
        "Sprawdź mapy"sv, // pl
        "Перевірте карти"sv, // uk
        "Haritalarınızı kontrol edin"sv, // tr
        "تحقق من خرائطك"sv, // ar
        "Ελέγξτε τους χάρτες σας"sv, // el
        "检查海图"sv, // zh
        "نقشه‌ها را بررسی کنید"sv, // fa
        "Проверите карте"sv, // sr
        "Zkontrolujte mapy"sv, // cs
        "Verificați hărțile"sv, // ro
        "Ellenőrizze a térképeket"sv, // hu
    },
    {
        "Checked"sv, // en
        "Verificada"sv, // es
        "Vérifiée"sv, // fr
        "Проверено"sv, // ru
        "Geprüft"sv, // de
        "Verificada"sv, // pt
        "Verificata"sv, // it
        "Getoetst"sv, // nl
        "Sjekket"sv, // nb
        "Kontrollerad"sv, // sv
        "Tarkistettu"sv, // fi
        "確認済み"sv, // ja
        "확인됨"sv, // ko
        "Sprawdzono"sv, // pl
        "Перевірено"sv, // uk
        "Denetlendi"sv, // tr
        "تم التحقق"sv, // ar
        "Ελέγχθηκε"sv, // el
        "已检查"sv, // zh
        "بررسی شد"sv, // fa
        "Проверено"sv, // sr
        "Ověřeno"sv, // cs
        "Verificat"sv, // ro
        "Ellenőrizve"sv, // hu
    },
    {
        "Checking"sv, // en
        "Verificando"sv, // es
        "Vérification"sv, // fr
        "Проверка"sv, // ru
        "Prüfung"sv, // de
        "Verificando"sv, // pt
        "Verifica…"sv, // it
        "Controleren"sv, // nl
        "Sjekker"sv, // nb
        "Kontrollerar"sv, // sv
        "Tarkistetaan"sv, // fi
        "確認中"sv, // ja
        "확인 중"sv, // ko
        "Sprawdzanie"sv, // pl
        "Перевірка"sv, // uk
        "Denetleniyor"sv, // tr
        "جار التحقق"sv, // ar
        "Έλεγχος"sv, // el
        "检查中"sv, // zh
        "در حال بررسی"sv, // fa
        "Провера"sv, // sr
        "Ověřování"sv, // cs
        "Verificare"sv, // ro
        "Ellenőrzés…"sv, // hu
    },
    {
        "Checking saved files"sv, // en
        "Revisando archivos"sv, // es
        "Contrôle des fichiers"sv, // fr
        "Проверка файлов"sv, // ru
        "Dateien prüfen"sv, // de
        "A verificar ficheiros"sv, // pt
        "Controllo file"sv, // it
        "Bestanden controleren"sv, // nl
        "Sjekker filer"sv, // nb
        "Kontrollerar filer"sv, // sv
        "Tarkistetaan tiedostoja"sv, // fi
        "保存ファイルを確認中"sv, // ja
        "저장된 파일 확인 중"sv, // ko
        "Sprawdzanie plików"sv, // pl
        "Перевірка файлів"sv, // uk
        "Dosyalar denetleniyor"sv, // tr
        "فحص الملفات المحفوظة"sv, // ar
        "Έλεγχος αρχείων"sv, // el
        "正在检查已保存的文件"sv, // zh
        "بررسی فایل‌ها"sv, // fa
        "Провера датотека"sv, // sr
        "Kontrola souborů"sv, // cs
        "Verificare fișiere"sv, // ro
        "Fájlok ellenőrzése"sv, // hu
    },
    {
        "Checking storage"sv, // en
        "Comprobando espacio"sv, // es
        "Vérification de l’espace"sv, // fr
        "Проверка места"sv, // ru
        "Speicher prüfen"sv, // de
        "A verificar espaço"sv, // pt
        "Controllo spazio"sv, // it
        "Opslag controleren"sv, // nl
        "Sjekker plass"sv, // nb
        "Kontrollerar utrymme"sv, // sv
        "Tarkistetaan tilaa"sv, // fi
        "空き容量を確認中"sv, // ja
        "저장 공간 확인 중"sv, // ko
        "Sprawdzanie miejsca"sv, // pl
        "Перевірка місця"sv, // uk
        "Alan denetleniyor"sv, // tr
        "فحص مساحة التخزين"sv, // ar
        "Έλεγχος χώρου"sv, // el
        "正在检查存储空间"sv, // zh
        "بررسی فضای ذخیره‌سازی"sv, // fa
        "Провера простора"sv, // sr
        "Kontrola místa"sv, // cs
        "Verificare spațiu"sv, // ro
        "Tárhely ellenőrzése"sv, // hu
    },
    {
        "Checking world basemap"sv, // en
        "Verificando el mapa mundial"sv, // es
        "Vérification du fond de carte"sv, // fr
        "Проверка карты мира"sv, // ru
        "Weltkarte prüfen"sv, // de
        "A verificar o mapa mundial"sv, // pt
        "Verifica carta mondiale"sv, // it
        "Wereldkaart controleren"sv, // nl
        "Sjekker verdenskart"sv, // nb
        "Kontrollerar världskartan"sv, // sv
        "Tarkistetaan maailmankarttaa"sv, // fi
        "世界地図を確認中"sv, // ja
        "세계 지도 확인 중"sv, // ko
        "Sprawdzanie mapy świata"sv, // pl
        "Перевірка карти світу"sv, // uk
        "Dünya haritası denetleniyor"sv, // tr
        "فحص خريطة العالم"sv, // ar
        "Έλεγχος παγκόσμιου χάρτη"sv, // el
        "正在检查世界底图"sv, // zh
        "بررسی نقشه جهان"sv, // fa
        "Провера карте света"sv, // sr
        "Kontrola mapy světa"sv, // cs
        "Verificare hartă mondială"sv, // ro
        "Világtérkép ellenőrzése"sv, // hu
    },
    {
        "Choose a folder"sv, // en
        "Elige una carpeta"sv, // es
        "Choisir un dossier"sv, // fr
        "Выберите папку"sv, // ru
        "Ordner auswählen"sv, // de
        "Escolher uma pasta"sv, // pt
        "Scegli cartella"sv, // it
        "Kies een map"sv, // nl
        "Velg mappe"sv, // nb
        "Välj mapp"sv, // sv
        "Valitse kansio"sv, // fi
        "フォルダーを選択"sv, // ja
        "폴더 선택"sv, // ko
        "Wybierz folder"sv, // pl
        "Виберіть теку"sv, // uk
        "Klasör seç"sv, // tr
        "اختر مجلدًا"sv, // ar
        "Επιλογή φακέλου"sv, // el
        "选择文件夹"sv, // zh
        "انتخاب پوشه"sv, // fa
        "Изабери фасциклу"sv, // sr
        "Vybrat složku"sv, // cs
        "Alege dosarul"sv, // ro
        "Mappa kiválasztása"sv, // hu
    },
    {
        "Choose a starting view"sv, // en
        "Elige la vista inicial"sv, // es
        "Choisir la vue initiale"sv, // fr
        "Выберите начальный вид"sv, // ru
        "Startansicht wählen"sv, // de
        "Escolher vista inicial"sv, // pt
        "Scegli vista iniziale"sv, // it
        "Beginweergave kiezen"sv, // nl
        "Velg startvisning"sv, // nb
        "Välj startvy"sv, // sv
        "Valitse aloitusnäkymä"sv, // fi
        "起動時の表示を選択"sv, // ja
        "시작 화면 선택"sv, // ko
        "Wybierz widok początkowy"sv, // pl
        "Виберіть початковий вигляд"sv, // uk
        "Başlangıç görünümünü seç"sv, // tr
        "اختر العرض الأولي"sv, // ar
        "Επιλογή αρχικής προβολής"sv, // el
        "选择启动视图"sv, // zh
        "انتخاب نمای آغازین"sv, // fa
        "Избор почетног приказа"sv, // sr
        "Vyberte úvodní pohled"sv, // cs
        "Alege vederea inițială"sv, // ro
        "Kezdőnézet kiválasztása"sv, // hu
    },
    {
        "Choose another folder"sv, // en
        "Elegir otra carpeta"sv, // es
        "Choisir un autre dossier"sv, // fr
        "Выбрать другую папку"sv, // ru
        "Anderen Ordner wählen"sv, // de
        "Escolher outra pasta"sv, // pt
        "Scegli un’altra cartella"sv, // it
        "Andere map kiezen"sv, // nl
        "Velg en annen mappe"sv, // nb
        "Välj en annan mapp"sv, // sv
        "Valitse toinen kansio"sv, // fi
        "別のフォルダーを選択"sv, // ja
        "다른 폴더 선택"sv, // ko
        "Wybierz inny folder"sv, // pl
        "Вибрати іншу теку"sv, // uk
        "Başka klasör seç"sv, // tr
        "اختر مجلدًا آخر"sv, // ar
        "Επιλογή άλλου φακέλου"sv, // el
        "选择其他文件夹"sv, // zh
        "انتخاب پوشه دیگر"sv, // fa
        "Изабери другу фасциклу"sv, // sr
        "Vybrat jinou složku"sv, // cs
        "Alege alt dosar"sv, // ro
        "Másik mappa választása"sv, // hu
    },
    {
        "Choose another name"sv, // en
        "Elija otro nombre"sv, // es
        "Choisir un autre nom"sv, // fr
        "Выберите другое имя"sv, // ru
        "Anderen Namen wählen"sv, // de
        "Escolha outro nome"sv, // pt
        "Scegli un altro nome"sv, // it
        "Kies een andere naam"sv, // nl
        "Velg et annet navn"sv, // nb
        "Välj ett annat namn"sv, // sv
        "Valitse toinen nimi"sv, // fi
        "別の名前を選択"sv, // ja
        "다른 이름 선택"sv, // ko
        "Wybierz inną nazwę"sv, // pl
        "Виберіть іншу назву"sv, // uk
        "Başka ad seçin"sv, // tr
        "اختر اسمًا آخر"sv, // ar
        "Επιλέξτε άλλο όνομα"sv, // el
        "请选择其他名称"sv, // zh
        "نام دیگری انتخاب کنید"sv, // fa
        "Изаберите друго име"sv, // sr
        "Vyberte jiný název"sv, // cs
        "Alegeți alt nume"sv, // ro
        "Válasszon másik nevet"sv, // hu
    },
    {
        "Choose chart regions"sv, // en
        "Elegir regiones"sv, // es
        "Choisir les zones"sv, // fr
        "Выберите районы плавания"sv, // ru
        "Regionen auswählen"sv, // de
        "Escolher regiões"sv, // pt
        "Scegli le zone"sv, // it
        "Kaartgebieden kiezen"sv, // nl
        "Velg kartområder"sv, // nb
        "Välj sjökortsområden"sv, // sv
        "Valitse kartta-alueet"sv, // fi
        "海域を選択"sv, // ja
        "해역 선택"sv, // ko
        "Wybierz akweny"sv, // pl
        "Виберіть райони плавання"sv, // uk
        "Harita bölgelerini seç"sv, // tr
        "اختر مناطق الخرائط"sv, // ar
        "Επιλογή περιοχών"sv, // el
        "选择海区"sv, // zh
        "انتخاب مناطق نقشه"sv, // fa
        "Изабери подручја"sv, // sr
        "Vybrat oblasti map"sv, // cs
        "Alege regiunile"sv, // ro
        "Térképrégiók kiválasztása"sv, // hu
    },
    {
        "Choose files with the world basemap."sv, // en
        "Elige archivos con el mapa mundial."sv, // es
        "Choisissez les fichiers du fond mondial."sv, // fr
        "Выберите файлы с картой мира."sv, // ru
        "Dateien mit Weltkarte auswählen."sv, // de
        "Escolha arquivos com o mapa mundial."sv, // pt
        "Scegli i file con la carta base mondiale."sv, // it
        "Kies bestanden met de wereldkaart."sv, // nl
        "Velg filer med verdenskartet."sv, // nb
        "Välj filer med världskartan."sv, // sv
        "Valitse maailmankartan tiedostot."sv, // fi
        "世界基本図のファイルを選択してください。"sv, // ja
        "세계 기본 지도 파일을 선택하세요."sv, // ko
        "Wybierz pliki z mapą świata."sv, // pl
        "Виберіть файли з картою світу."sv, // uk
        "Dünya haritası dosyalarını seçin."sv, // tr
        "اختر ملفات خريطة العالم."sv, // ar
        "Επιλέξτε αρχεία με τον παγκόσμιο χάρτη."sv, // el
        "选择包含世界底图的文件。"sv, // zh
        "فایل‌های نقشه جهان را انتخاب کنید."sv, // fa
        "Изаберите датотеке са картом света."sv, // sr
        "Vyberte soubory s mapou světa."sv, // cs
        "Alegeți fișierele cu harta lumii."sv, // ro
        "Válassza ki a világtérkép fájljait."sv, // hu
    },
    {
        "Clear"sv, // en
        "Borrar"sv, // es
        "Effacer"sv, // fr
        "Очистить"sv, // ru
        "Löschen"sv, // de
        "Limpar"sv, // pt
        "Cancella"sv, // it
        "Wissen"sv, // nl
        "Tøm"sv, // nb
        "Rensa"sv, // sv
        "Tyhjennä"sv, // fi
        "クリア"sv, // ja
        "지우기"sv, // ko
        "Wyczyść"sv, // pl
        "Очистити"sv, // uk
        "Temizle"sv, // tr
        "مسح"sv, // ar
        "Καθαρισμός"sv, // el
        "清除"sv, // zh
        "پاک کردن"sv, // fa
        "Обриши"sv, // sr
        "Vymazat"sv, // cs
        "Șterge"sv, // ro
        "Törlés"sv, // hu
    },
    {
        "Clearance"sv, // en
        "Resguardo"sv, // es
        "Marge"sv, // fr
        "Запас"sv, // ru
        "Freiraum"sv, // de
        "Folga"sv, // pt
        "Margine"sv, // it
        "Speling"sv, // nl
        "Klaring"sv, // nb
        "Marginal"sv, // sv
        "Vara"sv, // fi
        "余裕"sv, // ja
        "여유"sv, // ko
        "Zapas"sv, // pl
        "Запас"sv, // uk
        "Pay"sv, // tr
        "الخلوص"sv, // ar
        "Περιθώριο"sv, // el
        "净空"sv, // zh
        "فاصله"sv, // fa
        "Размак"sv, // sr
        "Rezerva"sv, // cs
        "Marjă"sv, // ro
        "Tartalék"sv, // hu
    },
    {
        "Close"sv, // en
        "Cerrar"sv, // es
        "Fermer"sv, // fr
        "Закрыть"sv, // ru
        "Schließen"sv, // de
        "Fechar"sv, // pt
        "Chiudi"sv, // it
        "Sluiten"sv, // nl
        "Lukk"sv, // nb
        "Stäng"sv, // sv
        "Sulje"sv, // fi
        "閉じる"sv, // ja
        "닫기"sv, // ko
        "Zamknij"sv, // pl
        "Закрити"sv, // uk
        "Kapat"sv, // tr
        "إغلاق"sv, // ar
        "Κλείσιμο"sv, // el
        "关闭"sv, // zh
        "بستن"sv, // fa
        "Затвори"sv, // sr
        "Zavřít"sv, // cs
        "Închide"sv, // ro
        "Bezár"sv, // hu
    },
    {
        "Coastlines"sv, // en
        "Costas"sv, // es
        "Traits de côte"sv, // fr
        "Береговые линии"sv, // ru
        "Küstenlinien"sv, // de
        "Linhas de costa"sv, // pt
        "Linee di costa"sv, // it
        "Kustlijnen"sv, // nl
        "Kystlinjer"sv, // nb
        "Kustlinjer"sv, // sv
        "Rantaviivat"sv, // fi
        "海岸線"sv, // ja
        "해안선"sv, // ko
        "Linie brzegowe"sv, // pl
        "Берегові лінії"sv, // uk
        "Kıyı çizgileri"sv, // tr
        "السواحل"sv, // ar
        "Ακτογραμμές"sv, // el
        "海岸线"sv, // zh
        "خطوط ساحلی"sv, // fa
        "Обалске линије"sv, // sr
        "Pobřežní čáry"sv, // cs
        "Linii de coastă"sv, // ro
        "Partvonalak"sv, // hu
    },
    {
        "Colors"sv, // en
        "Colores"sv, // es
        "Couleurs"sv, // fr
        "Цвета"sv, // ru
        "Farben"sv, // de
        "Cores"sv, // pt
        "Colori"sv, // it
        "Kleuren"sv, // nl
        "Farger"sv, // nb
        "Färger"sv, // sv
        "Värit"sv, // fi
        "配色"sv, // ja
        "색상"sv, // ko
        "Kolory"sv, // pl
        "Кольори"sv, // uk
        "Renkler"sv, // tr
        "الألوان"sv, // ar
        "Χρώματα"sv, // el
        "配色"sv, // zh
        "رنگ‌ها"sv, // fa
        "Боје"sv, // sr
        "Barvy"sv, // cs
        "Culori"sv, // ro
        "Színek"sv, // hu
    },
    {
        "Commercial vessel"sv, // en
        "Buque mercante"sv, // es
        "Navire de commerce"sv, // fr
        "Торговое судно"sv, // ru
        "Handelsschiff"sv, // de
        "Navio mercante"sv, // pt
        "Nave mercantile"sv, // it
        "Handelsschip"sv, // nl
        "Handelsfartøy"sv, // nb
        "Handelsfartyg"sv, // sv
        "Kauppa-alus"sv, // fi
        "商船"sv, // ja
        "상선"sv, // ko
        "Statek handlowy"sv, // pl
        "Торговельне судно"sv, // uk
        "Ticaret gemisi"sv, // tr
        "سفينة تجارية"sv, // ar
        "Εμπορικό"sv, // el
        "商船"sv, // zh
        "کشتی تجاری"sv, // fa
        "Трговачки брод"sv, // sr
        "Obchodní loď"sv, // cs
        "Navă comercială"sv, // ro
        "Kereskedelmi hajó"sv, // hu
    },
    {
        "Compare"sv, // en
        "Comparar"sv, // es
        "Comparer"sv, // fr
        "Сравнить"sv, // ru
        "Vergleichen"sv, // de
        "Comparar"sv, // pt
        "Confronta"sv, // it
        "Vergelijk"sv, // nl
        "Sammenlign"sv, // nb
        "Jämför"sv, // sv
        "Vertaa"sv, // fi
        "比較"sv, // ja
        "비교"sv, // ko
        "Porównaj"sv, // pl
        "Порівняти"sv, // uk
        "Karşılaştır"sv, // tr
        "مقارنة"sv, // ar
        "Σύγκριση"sv, // el
        "比较"sv, // zh
        "مقایسه"sv, // fa
        "Упореди"sv, // sr
        "Porovnat"sv, // cs
        "Compară"sv, // ro
        "Összevetés"sv, // hu
    },
    {
        "Compass"sv, // en
        "Compás"sv, // es
        "Compas"sv, // fr
        "Компас"sv, // ru
        "Kompass"sv, // de
        "Bússola"sv, // pt
        "Bussola"sv, // it
        "Kompas"sv, // nl
        "Kompass"sv, // nb
        "Kompass"sv, // sv
        "Kompassi"sv, // fi
        "コンパス"sv, // ja
        "나침반"sv, // ko
        "Kompas"sv, // pl
        "Компас"sv, // uk
        "Pusula"sv, // tr
        "البوصلة"sv, // ar
        "Πυξίδα"sv, // el
        "罗盘"sv, // zh
        "قطب‌نما"sv, // fa
        "Компас"sv, // sr
        "Kompas"sv, // cs
        "Busolă"sv, // ro
        "Iránytű"sv, // hu
    },
    {
        "Complete"sv, // en
        "Finalizada"sv, // es
        "Terminée"sv, // fr
        "Завершено"sv, // ru
        "Beendet"sv, // de
        "Concluída"sv, // pt
        "Terminata"sv, // it
        "Voltooid"sv, // nl
        "Ferdig"sv, // nb
        "Klar"sv, // sv
        "Valmis"sv, // fi
        "完了"sv, // ja
        "완료"sv, // ko
        "Koniec"sv, // pl
        "Завершено"sv, // uk
        "Bitti"sv, // tr
        "مكتمل"sv, // ar
        "Τέλος"sv, // el
        "已完成"sv, // zh
        "تمام"sv, // fa
        "Завршено"sv, // sr
        "Hotovo"sv, // cs
        "Finalizat"sv, // ro
        "Kész"sv, // hu
    },
    {
        "Confirm external antenna"sv, // en
        "Confirmar antena exterior"sv, // es
        "Confirmer l’antenne extérieure"sv, // fr
        "Подтвердить внешнюю антенну"sv, // ru
        "Externe Antenne bestätigen"sv, // de
        "Confirmar antena externa"sv, // pt
        "Conferma antenna esterna"sv, // it
        "Externe antenne bevestigen"sv, // nl
        "Bekreft ekstern antenne"sv, // nb
        "Bekräfta extern antenn"sv, // sv
        "Vahvista ulkoinen antenni"sv, // fi
        "外部アンテナを確認"sv, // ja
        "외부 안테나 확인"sv, // ko
        "Potwierdź antenę zewnętrzną"sv, // pl
        "Підтвердити зовнішню антену"sv, // uk
        "Harici anteni onayla"sv, // tr
        "تأكيد الهوائي الخارجي"sv, // ar
        "Επιβεβαίωση εξωτερικής κεραίας"sv, // el
        "确认外置天线"sv, // zh
        "تأیید آنتن خارجی"sv, // fa
        "Потврди спољну антену"sv, // sr
        "Potvrdit vnější anténu"sv, // cs
        "Confirmă antena externă"sv, // ro
        "Külső antenna megerősítése"sv, // hu
    },
    {
        "Confirm removal"sv, // en
        "Confirmar eliminación"sv, // es
        "Confirmer la suppression"sv, // fr
        "Подтвердите удаление"sv, // ru
        "Entfernen bestätigen"sv, // de
        "Confirmar remoção"sv, // pt
        "Conferma rimozione"sv, // it
        "Verwijderen bevestigen"sv, // nl
        "Bekreft fjerning"sv, // nb
        "Bekräfta borttagning"sv, // sv
        "Vahvista poisto"sv, // fi
        "削除の確認"sv, // ja
        "삭제 확인"sv, // ko
        "Potwierdź usunięcie"sv, // pl
        "Підтвердьте видалення"sv, // uk
        "Kaldırmayı onayla"sv, // tr
        "تأكيد الإزالة"sv, // ar
        "Επιβεβαίωση αφαίρεσης"sv, // el
        "确认移除"sv, // zh
        "تأیید حذف"sv, // fa
        "Потврди уклањање"sv, // sr
        "Potvrdit odebrání"sv, // cs
        "Confirmă eliminarea"sv, // ro
        "Eltávolítás megerősítése"sv, // hu
    },
    {
        "Connection failed. Reconnect and retry."sv, // en
        "Sin conexión. Conéctate y reintenta."sv, // es
        "Connexion impossible. Reconnectez-vous et réessayez."sv, // fr
        "Нет связи. Подключитесь и повторите попытку."sv, // ru
        "Verbindung prüfen und erneut versuchen."sv, // de
        "Sem conexão. Reconecte e tente de novo."sv, // pt
        "Connessione assente. Riconnettiti e riprova."sv, // it
        "Geen verbinding. Maak opnieuw verbinding en probeer opnieuw."sv, // nl
        "Ingen forbindelse. Koble til og prøv igjen."sv, // nb
        "Ingen anslutning. Anslut och försök igen."sv, // sv
        "Yhteysvirhe. Yhdistä ja yritä uudelleen."sv, // fi
        "接続できません。再接続して再試行してください。"sv, // ja
        "연결 실패. 다시 연결하고 재시도하세요."sv, // ko
        "Brak połączenia. Połącz się i spróbuj ponownie."sv, // pl
        "Немає зв’язку. Під’єднайтеся й повторіть."sv, // uk
        "Bağlantı yok. Bağlanıp tekrar deneyin."sv, // tr
        "فشل الاتصال. أعد الاتصال وحاول ثانية."sv, // ar
        "Χωρίς σύνδεση. Συνδεθείτε και δοκιμάστε ξανά."sv, // el
        "连接失败。请重新连接后重试。"sv, // zh
        "اتصال برقرار نشد. دوباره وصل شوید و تلاش کنید."sv, // fa
        "Нема везе. Повежите се и покушајте поново."sv, // sr
        "Chyba připojení. Připojte se a zkuste to znovu."sv, // cs
        "Conexiune eșuată. Reconectați-vă și reîncercați."sv, // ro
        "Nincs kapcsolat. Csatlakozzon és próbálja újra."sv, // hu
    },
    {
        "Constant heading"sv, // en
        "Rumbo constante"sv, // es
        "Cap constant"sv, // fr
        "Постоянный курс"sv, // ru
        "Konstanter Kurs"sv, // de
        "Rumo constante"sv, // pt
        "Rotta costante"sv, // it
        "Constante koers"sv, // nl
        "Konstant kurs"sv, // nb
        "Konstant kurs"sv, // sv
        "Vakiosuunta"sv, // fi
        "一定針路"sv, // ja
        "일정 침로"sv, // ko
        "Stały kurs"sv, // pl
        "Сталий курс"sv, // uk
        "Sabit rota"sv, // tr
        "اتجاه ثابت"sv, // ar
        "Σταθερή πορεία"sv, // el
        "恒定航向"sv, // zh
        "سمت ثابت"sv, // fa
        "Сталан курс"sv, // sr
        "Stálý kurz"sv, // cs
        "Drum constant"sv, // ro
        "Állandó irány"sv, // hu
    },
    {
        "Contours"sv, // en
        "Isóbatas"sv, // es
        "Isobathes"sv, // fr
        "Изобаты"sv, // ru
        "Tiefenlinien"sv, // de
        "Isóbatas"sv, // pt
        "Isobate"sv, // it
        "Dieptelijnen"sv, // nl
        "Dybdekurver"sv, // nb
        "Djupkurvor"sv, // sv
        "Syvyyskäyrät"sv, // fi
        "等深線"sv, // ja
        "등심선"sv, // ko
        "Izobaty"sv, // pl
        "Ізобати"sv, // uk
        "Eş derinlik eğrileri"sv, // tr
        "خطوط العمق"sv, // ar
        "Ισοβαθείς"sv, // el
        "等深线"sv, // zh
        "خطوط هم‌عمق"sv, // fa
        "Изобате"sv, // sr
        "Izobaty"sv, // cs
        "Izobate"sv, // ro
        "Mélységvonalak"sv, // hu
    },
    {
        "Coordinate grid"sv, // en
        "Cuadrícula de coordenadas"sv, // es
        "Grille de coordonnées"sv, // fr
        "Сетка координат"sv, // ru
        "Koordinatengitter"sv, // de
        "Grade de coordenadas"sv, // pt
        "Griglia di coordinate"sv, // it
        "Coördinatenraster"sv, // nl
        "Koordinatnett"sv, // nb
        "Koordinatnät"sv, // sv
        "Koordinaattiverkko"sv, // fi
        "経緯度線"sv, // ja
        "좌표 격자"sv, // ko
        "Siatka współrzędnych"sv, // pl
        "Сітка координат"sv, // uk
        "Koordinat ızgarası"sv, // tr
        "شبكة الإحداثيات"sv, // ar
        "Πλέγμα συντεταγμένων"sv, // el
        "经纬网"sv, // zh
        "شبکهٔ مختصات"sv, // fa
        "Координатна мрежа"sv, // sr
        "Souřadnicová síť"sv, // cs
        "Grilă de coordonate"sv, // ro
        "Koordináta-háló"sv, // hu
    },
    {
        "Could not open these charts. Check the folder."sv, // en
        "No se pueden abrir. Revisa la carpeta."sv, // es
        "Cartes illisibles. Vérifiez le dossier."sv, // fr
        "Не удалось открыть карты. Проверьте папку."sv, // ru
        "Karten nicht lesbar. Ordner prüfen."sv, // de
        "Falha ao abrir cartas. Verifique a pasta."sv, // pt
        "Impossibile aprire le carte. Controlla la cartella."sv, // it
        "Kan kaarten niet openen. Controleer de map."sv, // nl
        "Kan ikke åpne kartene. Sjekk mappen."sv, // nb
        "Kan inte öppna sjökorten. Kontrollera mappen."sv, // sv
        "Karttoja ei voi avata. Tarkista kansio."sv, // fi
        "海図を開けません。フォルダーを確認してください。"sv, // ja
        "해도를 열 수 없습니다. 폴더를 확인하세요."sv, // ko
        "Nie można otworzyć map. Sprawdź folder."sv, // pl
        "Не вдалося відкрити карти. Перевірте теку."sv, // uk
        "Haritalar açılamadı. Klasörü kontrol edin."sv, // tr
        "تعذر فتح الخرائط. تحقق من المجلد."sv, // ar
        "Αδυναμία ανοίγματος χαρτών. Ελέγξτε τον φάκελο."sv, // el
        "无法打开海图。请检查文件夹。"sv, // zh
        "نقشه باز نشد. پوشه را بررسی کنید."sv, // fa
        "Карте се не отварају. Проверите фасциклу."sv, // sr
        "Mapy nelze otevřít. Zkontrolujte složku."sv, // cs
        "Hărțile nu se deschid. Verificați dosarul."sv, // ro
        "A térképek nem nyithatók meg. Ellenőrizze a mappát."sv, // hu
    },
    {
        "Country or region"sv, // en
        "País o región"sv, // es
        "Pays ou région"sv, // fr
        "Страна или регион"sv, // ru
        "Land oder Region"sv, // de
        "País ou região"sv, // pt
        "Paese o regione"sv, // it
        "Land of regio"sv, // nl
        "Land eller område"sv, // nb
        "Land eller område"sv, // sv
        "Maa tai alue"sv, // fi
        "国または地域"sv, // ja
        "국가 또는 지역"sv, // ko
        "Kraj lub region"sv, // pl
        "Країна або регіон"sv, // uk
        "Ülke veya bölge"sv, // tr
        "البلد أو المنطقة"sv, // ar
        "Χώρα ή περιοχή"sv, // el
        "国家或地区"sv, // zh
        "کشور یا منطقه"sv, // fa
        "Држава или област"sv, // sr
        "Země nebo oblast"sv, // cs
        "Țară sau regiune"sv, // ro
        "Ország vagy régió"sv, // hu
    },
    {
        "Coverage"sv, // en
        "Cobertura"sv, // es
        "Couverture"sv, // fr
        "Покрытие"sv, // ru
        "Abdeckung"sv, // de
        "Cobertura"sv, // pt
        "Copertura"sv, // it
        "Dekking"sv, // nl
        "Dekning"sv, // nb
        "Täckning"sv, // sv
        "Kattavuus"sv, // fi
        "範囲"sv, // ja
        "범위"sv, // ko
        "Pokrycie"sv, // pl
        "Покриття"sv, // uk
        "Kapsam"sv, // tr
        "التغطية"sv, // ar
        "Κάλυψη"sv, // el
        "覆盖范围"sv, // zh
        "پوشش"sv, // fa
        "Покривеност"sv, // sr
        "Pokrytí"sv, // cs
        "Acoperire"sv, // ro
        "Lefedettség"sv, // hu
    },
    {
        "Cruising speed"sv, // en
        "Velocidad de crucero"sv, // es
        "Vitesse de croisière"sv, // fr
        "Крейсерская скорость"sv, // ru
        "Reisegeschwindigkeit"sv, // de
        "Velocidade de cruzeiro"sv, // pt
        "Velocità di crociera"sv, // it
        "Kruissnelheid"sv, // nl
        "Marsjfart"sv, // nb
        "Marschfart"sv, // sv
        "Matkanopeus"sv, // fi
        "巡航速度"sv, // ja
        "순항 속도"sv, // ko
        "Prędkość podróżna"sv, // pl
        "Крейсерська швидкість"sv, // uk
        "Seyir hızı"sv, // tr
        "سرعة الإبحار"sv, // ar
        "Ταχύτητα ταξιδιού"sv, // el
        "巡航速度"sv, // zh
        "سرعت گشت"sv, // fa
        "Брзина крстарења"sv, // sr
        "Cestovní rychlost"sv, // cs
        "Viteză de croazieră"sv, // ro
        "Utazósebesség"sv, // hu
    },
    {
        "Current stations"sv, // en
        "Estaciones de corriente"sv, // es
        "Stations de courant"sv, // fr
        "Посты течений"sv, // ru
        "Strömungsstationen"sv, // de
        "Estações de corrente"sv, // pt
        "Stazioni di corrente"sv, // it
        "Stroomstations"sv, // nl
        "Strømstasjoner"sv, // nb
        "Strömstationer"sv, // sv
        "Virtausasemat"sv, // fi
        "潮流観測所"sv, // ja
        "조류 관측소"sv, // ko
        "Stacje prądów"sv, // pl
        "Пости течій"sv, // uk
        "Akıntı istasyonları"sv, // tr
        "محطات التيار"sv, // ar
        "Σταθμοί ρευμάτων"sv, // el
        "潮流站"sv, // zh
        "ایستگاه‌های جریان"sv, // fa
        "Станице струја"sv, // sr
        "Stanice proudů"sv, // cs
        "Stații de curenți"sv, // ro
        "Áramlásmérő állomások"sv, // hu
    },
    {
        "Current view"sv, // en
        "Vista actual"sv, // es
        "Vue actuelle"sv, // fr
        "Область экрана"sv, // ru
        "Aktuelle Ansicht"sv, // de
        "Vista atual"sv, // pt
        "Vista attuale"sv, // it
        "Huidige weergave"sv, // nl
        "Gjeldende visning"sv, // nb
        "Aktuell vy"sv, // sv
        "Nykyinen näkymä"sv, // fi
        "現在の表示"sv, // ja
        "현재 화면"sv, // ko
        "Bieżący widok"sv, // pl
        "Область екрана"sv, // uk
        "Geçerli görünüm"sv, // tr
        "العرض الحالي"sv, // ar
        "Τρέχουσα προβολή"sv, // el
        "当前视图"sv, // zh
        "نمای فعلی"sv, // fa
        "Тренутни приказ"sv, // sr
        "Aktuální pohled"sv, // cs
        "Vedere curentă"sv, // ro
        "Jelenlegi nézet"sv, // hu
    },
    {
        "Cursor"sv, // en
        "Cursor"sv, // es
        "Curseur"sv, // fr
        "Курсор"sv, // ru
        "Cursor"sv, // de
        "Cursor"sv, // pt
        "Cursore"sv, // it
        "Cursor"sv, // nl
        "Markør"sv, // nb
        "Markör"sv, // sv
        "Kohdistin"sv, // fi
        "カーソル"sv, // ja
        "커서"sv, // ko
        "Kursor"sv, // pl
        "Курсор"sv, // uk
        "İmleç"sv, // tr
        "المؤشر"sv, // ar
        "Δείκτης"sv, // el
        "光标"sv, // zh
        "نشانگر"sv, // fa
        "Курсор"sv, // sr
        "Kurzor"sv, // cs
        "Cursor"sv, // ro
        "Kurzor"sv, // hu
    },
    {
        "Custom"sv, // en
        "Personalizado"sv, // es
        "Personnalisé"sv, // fr
        "Настроить"sv, // ru
        "Benutzerdefiniert"sv, // de
        "Personalizado"sv, // pt
        "Personalizzato"sv, // it
        "Aangepast"sv, // nl
        "Egendefinert"sv, // nb
        "Anpassat"sv, // sv
        "Mukautettu"sv, // fi
        "カスタム"sv, // ja
        "사용자 지정"sv, // ko
        "Własne"sv, // pl
        "Власні"sv, // uk
        "Özel"sv, // tr
        "مخصص"sv, // ar
        "Προσαρμογή"sv, // el
        "自定义"sv, // zh
        "سفارشی"sv, // fa
        "Прилагођено"sv, // sr
        "Vlastní"sv, // cs
        "Personalizat"sv, // ro
        "Egyéni"sv, // hu
    },
    {
        "Damaged data. Retry to check the files again."sv, // en
        "Datos dañados. Reintenta la verificación."sv, // es
        "Données endommagées. Réessayez pour vérifier les fichiers."sv, // fr
        "Данные повреждены. Повторите проверку файлов."sv, // ru
        "Dateien beschädigt. Erneut prüfen."sv, // de
        "Dados danificados. Tente verificar os arquivos novamente."sv, // pt
        "Dati danneggiati. Riprova a verificare i file."sv, // it
        "Beschadigde gegevens. Controleer de bestanden opnieuw."sv, // nl
        "Skadede data. Sjekk filene på nytt."sv, // nb
        "Skadade data. Kontrollera filerna igen."sv, // sv
        "Vioittuneita tietoja. Tarkista tiedostot uudelleen."sv, // fi
        "データが破損しています。再試行してファイルを確認してください。"sv, // ja
        "데이터 손상. 파일을 다시 확인하세요."sv, // ko
        "Uszkodzone dane. Ponownie sprawdź pliki."sv, // pl
        "Дані пошкоджено. Повторіть перевірку файлів."sv, // uk
        "Veriler bozuk. Dosyaları tekrar kontrol edin."sv, // tr
        "البيانات تالفة. أعد فحص الملفات."sv, // ar
        "Βλάβη δεδομένων. Ελέγξτε ξανά τα αρχεία."sv, // el
        "数据损坏。请重新检查文件。"sv, // zh
        "داده‌ها خراب است. فایل‌ها را دوباره بررسی کنید."sv, // fa
        "Подаци су оштећени. Поново проверите датотеке."sv, // sr
        "Poškozená data. Znovu zkontrolujte soubory."sv, // cs
        "Date deteriorate. Verificați din nou fișierele."sv, // ro
        "Sérült adatok. Ellenőrizze újra a fájlokat."sv, // hu
    },
    {
        "Day"sv, // en
        "Día"sv, // es
        "Jour"sv, // fr
        "День"sv, // ru
        "Tag"sv, // de
        "Dia"sv, // pt
        "Giorno"sv, // it
        "Dag"sv, // nl
        "Dag"sv, // nb
        "Dag"sv, // sv
        "Päivä"sv, // fi
        "昼"sv, // ja
        "주간"sv, // ko
        "Dzień"sv, // pl
        "День"sv, // uk
        "Gündüz"sv, // tr
        "نهار"sv, // ar
        "Ημέρα"sv, // el
        "白天"sv, // zh
        "روز"sv, // fa
        "Дан"sv, // sr
        "Den"sv, // cs
        "Zi"sv, // ro
        "Nappal"sv, // hu
    },
    {
        "Default folder"sv, // en
        "Carpeta predeterminada"sv, // es
        "Dossier par défaut"sv, // fr
        "Папка по умолчанию"sv, // ru
        "Standardordner"sv, // de
        "Pasta padrão"sv, // pt
        "Cartella predefinita"sv, // it
        "Standaardmap"sv, // nl
        "Standardmappe"sv, // nb
        "Standardmapp"sv, // sv
        "Oletuskansio"sv, // fi
        "標準フォルダー"sv, // ja
        "기본 폴더"sv, // ko
        "Folder domyślny"sv, // pl
        "Типова тека"sv, // uk
        "Varsayılan klasör"sv, // tr
        "المجلد الافتراضي"sv, // ar
        "Προεπιλεγμένος φάκελος"sv, // el
        "默认文件夹"sv, // zh
        "پوشه پیش‌فرض"sv, // fa
        "Подразумевана фасцикла"sv, // sr
        "Výchozí složka"sv, // cs
        "Dosar implicit"sv, // ro
        "Alapértelmezett mappa"sv, // hu
    },
    {
        "Delete"sv, // en
        "Eliminar"sv, // es
        "Supprimer"sv, // fr
        "Удалить"sv, // ru
        "Löschen"sv, // de
        "Excluir"sv, // pt
        "Elimina"sv, // it
        "Wis"sv, // nl
        "Slett"sv, // nb
        "Radera"sv, // sv
        "Poista"sv, // fi
        "削除"sv, // ja
        "삭제"sv, // ko
        "Usuń"sv, // pl
        "Видалити"sv, // uk
        "Sil"sv, // tr
        "حذف"sv, // ar
        "Διαγραφή"sv, // el
        "删除"sv, // zh
        "حذف"sv, // fa
        "Обриши"sv, // sr
        "Smazat"sv, // cs
        "Șterge"sv, // ro
        "Törlés"sv, // hu
    },
    {
        "Depth"sv, // en
        "Profundidad"sv, // es
        "Profondeur"sv, // fr
        "Глубина"sv, // ru
        "Tiefe"sv, // de
        "Profundidade"sv, // pt
        "Profondità"sv, // it
        "Diepte"sv, // nl
        "Dybde"sv, // nb
        "Djup"sv, // sv
        "Syvyys"sv, // fi
        "水深"sv, // ja
        "수심"sv, // ko
        "Głębokość"sv, // pl
        "Глибина"sv, // uk
        "Derinlik"sv, // tr
        "العمق"sv, // ar
        "Βάθος"sv, // el
        "水深"sv, // zh
        "عمق"sv, // fa
        "Дубина"sv, // sr
        "Hloubka"sv, // cs
        "Adâncime"sv, // ro
        "Mélység"sv, // hu
    },
    {
        "Depth soundings"sv, // en
        "Sondas"sv, // es
        "Sondes"sv, // fr
        "Отметки глубин"sv, // ru
        "Tiefenzahlen"sv, // de
        "Sondagens"sv, // pt
        "Scandagli"sv, // it
        "Dieptecijfers"sv, // nl
        "Dybdetall"sv, // nb
        "Djupsiffror"sv, // sv
        "Syvyysluvut"sv, // fi
        "水深値"sv, // ja
        "수심값"sv, // ko
        "Głębokości"sv, // pl
        "Позначки глибин"sv, // uk
        "Derinlik değerleri"sv, // tr
        "قياسات العمق"sv, // ar
        "Βυθομετρήσεις"sv, // el
        "水深点"sv, // zh
        "عمق‌ها"sv, // fa
        "Дубине"sv, // sr
        "Hloubky"sv, // cs
        "Sondaje"sv, // ro
        "Mélységadatok"sv, // hu
    },
    {
        "Depth ±"sv, // en
        "Fondo ±"sv, // es
        "Fond ±"sv, // fr
        "Глубина ±"sv, // ru
        "Tiefe ±"sv, // de
        "Fundo ±"sv, // pt
        "Fondo ±"sv, // it
        "Diepte ±"sv, // nl
        "Dybde ±"sv, // nb
        "Djup ±"sv, // sv
        "Syvyys ±"sv, // fi
        "水深 ±"sv, // ja
        "수심 ±"sv, // ko
        "Głębokość ±"sv, // pl
        "Глибина ±"sv, // uk
        "Derinlik ±"sv, // tr
        "العمق ±"sv, // ar
        "Βάθος ±"sv, // el
        "水深 ±"sv, // zh
        "عمق ±"sv, // fa
        "Дубина ±"sv, // sr
        "Hloubka ±"sv, // cs
        "Adâncime ±"sv, // ro
        "Mélység ±"sv, // hu
    },
    {
        "Depths in"sv, // en
        "Profundidades en"sv, // es
        "Profondeurs en"sv, // fr
        "Глубины в"sv, // ru
        "Tiefen in"sv, // de
        "Profundidades em"sv, // pt
        "Profondità in"sv, // it
        "Diepten in"sv, // nl
        "Dybder i"sv, // nb
        "Djup i"sv, // sv
        "Syvyysyksikkö"sv, // fi
        "水深単位"sv, // ja
        "수심 단위"sv, // ko
        "Głębokości w"sv, // pl
        "Глибини в"sv, // uk
        "Derinlik birimi"sv, // tr
        "وحدة العمق"sv, // ar
        "Βάθη σε"sv, // el
        "水深单位"sv, // zh
        "واحد عمق"sv, // fa
        "Дубине у"sv, // sr
        "Hloubky v"sv, // cs
        "Adâncimi în"sv, // ro
        "Mélységegység"sv, // hu
    },
    {
        "Depths unknown"sv, // en
        "Profundidad desconocida"sv, // es
        "Profondeurs inconnues"sv, // fr
        "Глубины неизвестны"sv, // ru
        "Tiefen unbekannt"sv, // de
        "Profundidades desconhecidas"sv, // pt
        "Profondità sconosciute"sv, // it
        "Diepten onbekend"sv, // nl
        "Ukjente dybder"sv, // nb
        "Okända djup"sv, // sv
        "Syvyydet tuntemattomia"sv, // fi
        "水深不明"sv, // ja
        "수심 미상"sv, // ko
        "Głębokości nieznane"sv, // pl
        "Глибини невідомі"sv, // uk
        "Derinlik bilinmiyor"sv, // tr
        "الأعماق مجهولة"sv, // ar
        "Άγνωστα βάθη"sv, // el
        "水深未知"sv, // zh
        "عمق نامشخص"sv, // fa
        "Дубине непознате"sv, // sr
        "Neznámé hloubky"sv, // cs
        "Adâncimi necunoscute"sv, // ro
        "Ismeretlen mélység"sv, // hu
    },
    {
        "Detail"sv, // en
        "Detalle"sv, // es
        "Détail"sv, // fr
        "Детализация"sv, // ru
        "Detailgrad"sv, // de
        "Detalhe"sv, // pt
        "Dettaglio"sv, // it
        "Detail"sv, // nl
        "Detaljer"sv, // nb
        "Detaljnivå"sv, // sv
        "Tarkkuus"sv, // fi
        "詳細度"sv, // ja
        "상세도"sv, // ko
        "Szczegółowość"sv, // pl
        "Деталізація"sv, // uk
        "Ayrıntı"sv, // tr
        "التفاصيل"sv, // ar
        "Λεπτομέρεια"sv, // el
        "详细程度"sv, // zh
        "جزئیات"sv, // fa
        "Детаљност"sv, // sr
        "Podrobnost"sv, // cs
        "Detaliu"sv, // ro
        "Részletesség"sv, // hu
    },
    {
        "Detailed charts are unavailable for this area."sv, // en
        "No hay cartas detalladas de esta zona."sv, // es
        "Pas de cartes détaillées pour cette zone."sv, // fr
        "Нет подробных карт этого района."sv, // ru
        "Keine Detailkarten für dieses Gebiet."sv, // de
        "Sem cartas detalhadas desta área."sv, // pt
        "Nessuna carta dettagliata per questa zona."sv, // it
        "Geen detailkaarten voor dit gebied."sv, // nl
        "Ingen detaljerte kart for dette området."sv, // nb
        "Inga detaljerade sjökort för området."sv, // sv
        "Alueelta ei ole tarkkoja karttoja."sv, // fi
        "この海域の詳細な海図はありません。"sv, // ja
        "이 지역의 상세 해도가 없습니다."sv, // ko
        "Brak dokładnych map tego obszaru."sv, // pl
        "Немає докладних карт цієї місцевості."sv, // uk
        "Bölgenin ayrıntılı haritası yok."sv, // tr
        "لا خرائط تفصيلية لهذه المنطقة."sv, // ar
        "Δεν υπάρχουν λεπτομερείς χάρτες εδώ."sv, // el
        "此区域没有详细海图。"sv, // zh
        "نقشه دقیق این منطقه موجود نیست."sv, // fa
        "Нема детаљних карата за ово подручје."sv, // sr
        "Pro tuto oblast nejsou podrobné mapy."sv, // cs
        "Nu există hărți detaliate pentru zonă."sv, // ro
        "Nincs részletes térkép erről a területről."sv, // hu
    },
    {
        "Details"sv, // en
        "Detalles"sv, // es
        "Détails"sv, // fr
        "Сведения"sv, // ru
        "Details"sv, // de
        "Detalhes"sv, // pt
        "Dettagli"sv, // it
        "Details"sv, // nl
        "Detaljer"sv, // nb
        "Detaljer"sv, // sv
        "Tiedot"sv, // fi
        "詳細"sv, // ja
        "상세 정보"sv, // ko
        "Szczegóły"sv, // pl
        "Деталі"sv, // uk
        "Ayrıntılar"sv, // tr
        "التفاصيل"sv, // ar
        "Λεπτομέρειες"sv, // el
        "详情"sv, // zh
        "جزئیات"sv, // fa
        "Детаљи"sv, // sr
        "Podrobnosti"sv, // cs
        "Detalii"sv, // ro
        "Részletek"sv, // hu
    },
    {
        "Dimensions"sv, // en
        "Dimensiones"sv, // es
        "Dimensions"sv, // fr
        "Размеры"sv, // ru
        "Abmessungen"sv, // de
        "Dimensões"sv, // pt
        "Dimensioni"sv, // it
        "Afmetingen"sv, // nl
        "Mål"sv, // nb
        "Mått"sv, // sv
        "Mitat"sv, // fi
        "寸法"sv, // ja
        "치수"sv, // ko
        "Wymiary"sv, // pl
        "Розміри"sv, // uk
        "Boyutlar"sv, // tr
        "الأبعاد"sv, // ar
        "Διαστάσεις"sv, // el
        "尺寸"sv, // zh
        "ابعاد"sv, // fa
        "Димензије"sv, // sr
        "Rozměry"sv, // cs
        "Dimensiuni"sv, // ro
        "Méretek"sv, // hu
    },
    {
        "Distance"sv, // en
        "Distancia"sv, // es
        "Distance"sv, // fr
        "Расстояние"sv, // ru
        "Entfernung"sv, // de
        "Distância"sv, // pt
        "Distanza"sv, // it
        "Afstand"sv, // nl
        "Avstand"sv, // nb
        "Avstånd"sv, // sv
        "Etäisyys"sv, // fi
        "距離"sv, // ja
        "거리"sv, // ko
        "Odległość"sv, // pl
        "Відстань"sv, // uk
        "Mesafe"sv, // tr
        "المسافة"sv, // ar
        "Απόσταση"sv, // el
        "距离"sv, // zh
        "فاصله"sv, // fa
        "Удаљеност"sv, // sr
        "Vzdálenost"sv, // cs
        "Distanță"sv, // ro
        "Távolság"sv, // hu
    },
    {
        "Download"sv, // en
        "Descarga"sv, // es
        "Téléchargement"sv, // fr
        "Загрузка"sv, // ru
        "Download"sv, // de
        "Download"sv, // pt
        "Download"sv, // it
        "Downloaden"sv, // nl
        "Nedlasting"sv, // nb
        "Nedladdning"sv, // sv
        "Lataus"sv, // fi
        "ダウンロード"sv, // ja
        "다운로드"sv, // ko
        "Pobieranie"sv, // pl
        "Завантаження"sv, // uk
        "İndirme"sv, // tr
        "التنزيل"sv, // ar
        "Λήψη"sv, // el
        "下载"sv, // zh
        "دریافت"sv, // fa
        "Преузимање"sv, // sr
        "Stažení"sv, // cs
        "Descărcare"sv, // ro
        "Letöltés"sv, // hu
    },
    {
        "Download details"sv, // en
        "Detalles de descarga"sv, // es
        "Détails du téléchargement"sv, // fr
        "Сведения о загрузке"sv, // ru
        "Download-Details"sv, // de
        "Detalhes do download"sv, // pt
        "Dettagli download"sv, // it
        "Downloadgegevens"sv, // nl
        "Nedlastingsdetaljer"sv, // nb
        "Nedladdningsdetaljer"sv, // sv
        "Latauksen tiedot"sv, // fi
        "ダウンロードの詳細"sv, // ja
        "다운로드 세부 정보"sv, // ko
        "Szczegóły pobierania"sv, // pl
        "Подробиці завантаження"sv, // uk
        "İndirme ayrıntıları"sv, // tr
        "تفاصيل التنزيل"sv, // ar
        "Στοιχεία λήψης"sv, // el
        "下载详情"sv, // zh
        "جزئیات دریافت"sv, // fa
        "Детаљи преузимања"sv, // sr
        "Podrobnosti stahování"sv, // cs
        "Detalii descărcare"sv, // ro
        "Letöltés részletei"sv, // hu
    },
    {
        "Download packs for offline use"sv, // en
        "Descargar paquetes para usar sin conexión"sv, // es
        "Télécharger les cartes hors ligne"sv, // fr
        "Скачать карты для работы без сети"sv, // ru
        "Pakete zur Offline-Nutzung herunterladen"sv, // de
        "Descarregar para uso sem ligação"sv, // pt
        "Scarica per l’uso senza rete"sv, // it
        "Kaarten voor offline gebruik ophalen"sv, // nl
        "Last ned kart for frakoblet bruk"sv, // nb
        "Hämta kartor för bruk utan nät"sv, // sv
        "Lataa kartat käyttöön ilman verkkoa"sv, // fi
        "オフライン用にダウンロード"sv, // ja
        "오프라인용 패키지 다운로드"sv, // ko
        "Pobierz mapy do pracy bez sieci"sv, // pl
        "Завантажити для роботи без мережі"sv, // uk
        "Çevrimdışı kullanım için indir"sv, // tr
        "نزّل الحزم للاستخدام دون اتصال"sv, // ar
        "Λήψη για χρήση χωρίς σύνδεση"sv, // el
        "下载供离线使用的海图包"sv, // zh
        "دانلود برای استفاده آفلاین"sv, // fa
        "Преузми карте за рад ван мреже"sv, // sr
        "Stáhnout pro použití bez sítě"sv, // cs
        "Descarcă pentru utilizare fără rețea"sv, // ro
        "Letöltés hálózat nélküli használathoz"sv, // hu
    },
    {
        "Downloaded"sv, // en
        "Descargado"sv, // es
        "Téléchargé"sv, // fr
        "Загружено"sv, // ru
        "Heruntergeladen"sv, // de
        "Transferido"sv, // pt
        "Scaricato"sv, // it
        "Gedownload"sv, // nl
        "Lastet ned"sv, // nb
        "Hämtat"sv, // sv
        "Ladattu"sv, // fi
        "ダウンロード済み"sv, // ja
        "다운로드 완료"sv, // ko
        "Pobrano"sv, // pl
        "Завантажено"sv, // uk
        "İndirildi"sv, // tr
        "تم التنزيل"sv, // ar
        "Η λήψη ολοκληρώθηκε"sv, // el
        "已下载"sv, // zh
        "دانلود شد"sv, // fa
        "Преузето"sv, // sr
        "Staženo"sv, // cs
        "Descărcat"sv, // ro
        "Letöltve"sv, // hu
    },
    {
        "Downloading"sv, // en
        "Descargando"sv, // es
        "Téléchargement"sv, // fr
        "Загрузка"sv, // ru
        "Wird geladen"sv, // de
        "A transferir"sv, // pt
        "Scaricamento"sv, // it
        "Downloaden"sv, // nl
        "Laster ned"sv, // nb
        "Hämtar"sv, // sv
        "Ladataan"sv, // fi
        "ダウンロード中"sv, // ja
        "다운로드 중"sv, // ko
        "Pobieranie"sv, // pl
        "Завантаження"sv, // uk
        "İndiriliyor"sv, // tr
        "جارٍ التنزيل"sv, // ar
        "Λήψη"sv, // el
        "下载中"sv, // zh
        "در حال دانلود"sv, // fa
        "Преузимање"sv, // sr
        "Stahování"sv, // cs
        "Descărcare"sv, // ro
        "Letöltés"sv, // hu
    },
    {
        "Downloading charts"sv, // en
        "Descargando cartas"sv, // es
        "Téléchargement des cartes"sv, // fr
        "Загрузка карт"sv, // ru
        "Karten herunterladen"sv, // de
        "A transferir cartas"sv, // pt
        "Scaricamento carte"sv, // it
        "Kaarten downloaden"sv, // nl
        "Laster ned kart"sv, // nb
        "Hämtar kartor"sv, // sv
        "Ladataan karttoja"sv, // fi
        "海図をダウンロード中"sv, // ja
        "해도 다운로드 중"sv, // ko
        "Pobieranie map"sv, // pl
        "Завантаження карт"sv, // uk
        "Haritalar indiriliyor"sv, // tr
        "تنزيل الخرائط"sv, // ar
        "Λήψη χαρτών"sv, // el
        "正在下载海图"sv, // zh
        "دانلود نقشه‌ها"sv, // fa
        "Преузимање карата"sv, // sr
        "Stahování map"sv, // cs
        "Descărcare hărți"sv, // ro
        "Térképek letöltése"sv, // hu
    },
    {
        "Draft"sv, // en
        "Borrador"sv, // es
        "Ébauche"sv, // fr
        "Черновик"sv, // ru
        "Entwurf"sv, // de
        "Rascunho"sv, // pt
        "Bozza"sv, // it
        "Concept"sv, // nl
        "Utkast"sv, // nb
        "Utkast"sv, // sv
        "Luonnos"sv, // fi
        "概略"sv, // ja
        "초안"sv, // ko
        "Szkic"sv, // pl
        "Чернетка"sv, // uk
        "Taslak"sv, // tr
        "مسودة"sv, // ar
        "Πρόχειρο"sv, // el
        "草图"sv, // zh
        "پیش‌نویس"sv, // fa
        "Нацрт"sv, // sr
        "Návrh"sv, // cs
        "Schiță"sv, // ro
        "Vázlat"sv, // hu
    },
    {
        "Draft changed"sv, // en
        "Borrador modificado"sv, // es
        "Brouillon modifié"sv, // fr
        "Черновик изменён"sv, // ru
        "Entwurf geändert"sv, // de
        "Rascunho alterado"sv, // pt
        "Bozza modificata"sv, // it
        "Concept gewijzigd"sv, // nl
        "Utkast endret"sv, // nb
        "Utkast ändrat"sv, // sv
        "Luonnos muuttunut"sv, // fi
        "下書きが変更されました"sv, // ja
        "초안이 변경됨"sv, // ko
        "Szkic zmieniony"sv, // pl
        "Чернетку змінено"sv, // uk
        "Taslak değişti"sv, // tr
        "تغيّرت المسودة"sv, // ar
        "Το προσχέδιο άλλαξε"sv, // el
        "草稿已更改"sv, // zh
        "پیش‌نویس تغییر کرد"sv, // fa
        "Нацрт је измењен"sv, // sr
        "Koncept se změnil"sv, // cs
        "Ciorna a fost modificată"sv, // ro
        "A piszkozat megváltozott"sv, // hu
    },
    {
        "Drag the marker or enter distances."sv, // en
        "Arrastra el marcador o introduce las distancias."sv, // es
        "Déplacez le repère ou saisissez les distances."sv, // fr
        "Переместите метку или задайте расстояния."sv, // ru
        "Markierung ziehen oder Abstände eingeben."sv, // de
        "Arraste o marcador ou indique as distâncias."sv, // pt
        "Sposta il punto o indica le distanze."sv, // it
        "Sleep de stip of voer afstanden in."sv, // nl
        "Dra merket eller angi avstander."sv, // nb
        "Dra markören eller ange avstånd."sv, // sv
        "Siirrä merkkiä tai anna etäisyydet."sv, // fi
        "マーカーを動かすか距離を入力します。"sv, // ja
        "표시를 끌거나 거리를 입력하세요."sv, // ko
        "Przesuń znacznik lub podaj odległości."sv, // pl
        "Перетягніть мітку або вкажіть відстані."sv, // uk
        "İşareti sürükleyin veya mesafeleri girin."sv, // tr
        "اسحب العلامة أو أدخل المسافات."sv, // ar
        "Σύρετε το σημείο ή δώστε αποστάσεις."sv, // el
        "拖动标记或输入距离。"sv, // zh
        "نشانگر را بکشید یا فاصله‌ها را وارد کنید."sv, // fa
        "Померите ознаку или унесите растојања."sv, // sr
        "Posuňte značku nebo zadejte vzdálenosti."sv, // cs
        "Mutați marcajul sau introduceți distanțele."sv, // ro
        "Húzza a jelölőt vagy adja meg a távolságokat."sv, // hu
    },
    {
        "Duplicate"sv, // en
        "Duplicar"sv, // es
        "Dupliquer"sv, // fr
        "Копировать"sv, // ru
        "Kopieren"sv, // de
        "Duplicar"sv, // pt
        "Duplica"sv, // it
        "Kopieer"sv, // nl
        "Kopier"sv, // nb
        "Kopiera"sv, // sv
        "Kopioi"sv, // fi
        "複製"sv, // ja
        "복제"sv, // ko
        "Kopiuj"sv, // pl
        "Копіювати"sv, // uk
        "Kopyala"sv, // tr
        "نسخ"sv, // ar
        "Αντιγραφή"sv, // el
        "复制"sv, // zh
        "کپی"sv, // fa
        "Копирај"sv, // sr
        "Kopírovat"sv, // cs
        "Duplică"sv, // ro
        "Másolás"sv, // hu
    },
    {
        "Dusk"sv, // en
        "Ocaso"sv, // es
        "Crépuscule"sv, // fr
        "Сумерки"sv, // ru
        "Dämmerung"sv, // de
        "Crepúsculo"sv, // pt
        "Crepuscolo"sv, // it
        "Schemer"sv, // nl
        "Skumring"sv, // nb
        "Skymning"sv, // sv
        "Hämärä"sv, // fi
        "夕暮れ"sv, // ja
        "황혼"sv, // ko
        "Zmierzch"sv, // pl
        "Сутінки"sv, // uk
        "Alacakaranlık"sv, // tr
        "شفق"sv, // ar
        "Σούρουπο"sv, // el
        "黄昏"sv, // zh
        "گرگ‌ومیش"sv, // fa
        "Сумрак"sv, // sr
        "Soumrak"sv, // cs
        "Amurg"sv, // ro
        "Alkony"sv, // hu
    },
    {
        "ENC selected"sv, // en
        "ENC seleccionada"sv, // es
        "ENC sélectionnée"sv, // fr
        "Выбрана ENC"sv, // ru
        "ENC ausgewählt"sv, // de
        "ENC selecionada"sv, // pt
        "ENC selezionata"sv, // it
        "ENC gekozen"sv, // nl
        "ENC valgt"sv, // nb
        "ENC valt"sv, // sv
        "ENC valittu"sv, // fi
        "ENC 選択中"sv, // ja
        "ENC 선택됨"sv, // ko
        "Wybrano ENC"sv, // pl
        "Вибрано ENC"sv, // uk
        "ENC seçildi"sv, // tr
        "تم اختيار ENC"sv, // ar
        "Επιλέχθηκε ENC"sv, // el
        "已选择 ENC"sv, // zh
        "ENC انتخاب شد"sv, // fa
        "Изабран ENC"sv, // sr
        "Vybrána ENC"sv, // cs
        "ENC selectată"sv, // ro
        "ENC kiválasztva"sv, // hu
    },
    {
        "EXTREME OVERZOOM"sv, // en
        "ZOOM EXTREMO"sv, // es
        "SURZOOM EXTRÊME"sv, // fr
        "КРАЙНЕЕ УВЕЛИЧЕНИЕ"sv, // ru
        "EXTREMER ÜBERZOOM"sv, // de
        "ZOOM EXTREMO"sv, // pt
        "ZOOM ESTREMO"sv, // it
        "EXTREME OVERZOOM"sv, // nl
        "EKSTREM OVERZOOM"sv, // nb
        "EXTREM ÖVERZOOM"sv, // sv
        "ÄÄRIMMÄINEN SUURENNUS"sv, // fi
        "極端な過拡大"sv, // ja
        "극심한 과대 확대"sv, // ko
        "SKRAJNE POWIĘKSZENIE"sv, // pl
        "НАДМІРНЕ ЗБІЛЬШЕННЯ!"sv, // uk
        "ÇOK AŞIRI BÜYÜTME"sv, // tr
        "تكبير مفرط جدًا"sv, // ar
        "ΑΚΡΑΙΑ ΜΕΓΕΘΥΝΣΗ"sv, // el
        "极度放大"sv, // zh
        "بزرگنمایی بسیار زیاد"sv, // fa
        "КРАЈЊЕ УВЕЋАЊЕ"sv, // sr
        "EXTRÉMNÍ ZVĚTŠENÍ"sv, // cs
        "MĂRIRE EXTREMĂ"sv, // ro
        "EXTRÉM NAGYÍTÁS"sv, // hu
    },
    {
        "Earlier"sv, // en
        "Antes"sv, // es
        "Avancer"sv, // fr
        "Раньше"sv, // ru
        "Früher"sv, // de
        "Antes"sv, // pt
        "Prima"sv, // it
        "Eerder"sv, // nl
        "Tidligere"sv, // nb
        "Tidigare"sv, // sv
        "Aiemmin"sv, // fi
        "前へ"sv, // ja
        "앞으로"sv, // ko
        "Wcześniej"sv, // pl
        "Раніше"sv, // uk
        "Önce"sv, // tr
        "قبل"sv, // ar
        "Πριν"sv, // el
        "提前"sv, // zh
        "قبل"sv, // fa
        "Раније"sv, // sr
        "Dříve"sv, // cs
        "Înainte"sv, // ro
        "Előrébb"sv, // hu
    },
    {
        "Edit"sv, // en
        "Editar"sv, // es
        "Modifier"sv, // fr
        "Изменить"sv, // ru
        "Bearbeiten"sv, // de
        "Editar"sv, // pt
        "Modifica"sv, // it
        "Bewerk"sv, // nl
        "Rediger"sv, // nb
        "Ändra"sv, // sv
        "Muokkaa"sv, // fi
        "編集"sv, // ja
        "편집"sv, // ko
        "Edytuj"sv, // pl
        "Змінити"sv, // uk
        "Düzenle"sv, // tr
        "تحرير"sv, // ar
        "Αλλαγή"sv, // el
        "编辑"sv, // zh
        "ویرایش"sv, // fa
        "Измени"sv, // sr
        "Upravit"sv, // cs
        "Editează"sv, // ro
        "Szerkesztés"sv, // hu
    },
    {
        "Edition"sv, // en
        "Edición"sv, // es
        "Édition"sv, // fr
        "Издание"sv, // ru
        "Ausgabe"sv, // de
        "Edição"sv, // pt
        "Edizione"sv, // it
        "Editie"sv, // nl
        "Utgave"sv, // nb
        "Utgåva"sv, // sv
        "Painos"sv, // fi
        "版"sv, // ja
        "판"sv, // ko
        "Wydanie"sv, // pl
        "Видання"sv, // uk
        "Baskı"sv, // tr
        "الطبعة"sv, // ar
        "Έκδοση"sv, // el
        "版本"sv, // zh
        "ویرایش"sv, // fa
        "Издање"sv, // sr
        "Vydání"sv, // cs
        "Ediție"sv, // ro
        "Kiadás"sv, // hu
    },
    {
        "Effective"sv, // en
        "Efectivo"sv, // es
        "Effectif"sv, // fr
        "Действует"sv, // ru
        "Wirksam"sv, // de
        "Efetivo"sv, // pt
        "Effettivo"sv, // it
        "Actief"sv, // nl
        "Gjeldende"sv, // nb
        "Gällande"sv, // sv
        "Voimassa"sv, // fi
        "適用値"sv, // ja
        "적용"sv, // ko
        "Aktywne"sv, // pl
        "Діє"sv, // uk
        "Geçerli"sv, // tr
        "الفعلي"sv, // ar
        "Ισχύει"sv, // el
        "生效值"sv, // zh
        "فعال"sv, // fa
        "Важи"sv, // sr
        "Platné"sv, // cs
        "Efectiv"sv, // ro
        "Érvényes"sv, // hu
    },
    {
        "Elevation"sv, // en
        "Elevación"sv, // es
        "Hauteur"sv, // fr
        "Высота"sv, // ru
        "Höhe"sv, // de
        "Altura"sv, // pt
        "Altezza"sv, // it
        "Hoogte"sv, // nl
        "Høyde"sv, // nb
        "Höjd"sv, // sv
        "Korkeus"sv, // fi
        "高さ"sv, // ja
        "높이"sv, // ko
        "Wysokość"sv, // pl
        "Висота"sv, // uk
        "Yükseklik"sv, // tr
        "الارتفاع"sv, // ar
        "Ύψος"sv, // el
        "高度"sv, // zh
        "ارتفاع"sv, // fa
        "Висина"sv, // sr
        "Výška"sv, // cs
        "Înălțime"sv, // ro
        "Magasság"sv, // hu
    },
    {
        "End"sv, // en
        "Terminar"sv, // es
        "Terminer"sv, // fr
        "Завершить"sv, // ru
        "Beenden"sv, // de
        "Terminar"sv, // pt
        "Termina"sv, // it
        "Beëindigen"sv, // nl
        "Avslutt"sv, // nb
        "Avsluta"sv, // sv
        "Lopeta"sv, // fi
        "終了"sv, // ja
        "종료"sv, // ko
        "Zakończ"sv, // pl
        "Завершити"sv, // uk
        "Bitir"sv, // tr
        "إنهاء"sv, // ar
        "Τέλος"sv, // el
        "结束"sv, // zh
        "پایان"sv, // fa
        "Заврши"sv, // sr
        "Ukončit"sv, // cs
        "Încheie"sv, // ro
        "Befejezés"sv, // hu
    },
    {
        "End and delete the mark?"sv, // en
        "¿Terminar y borrar la marca?"sv, // es
        "Terminer et effacer la marque ?"sv, // fr
        "Завершить и удалить метку?"sv, // ru
        "Beenden und Marke löschen?"sv, // de
        "Terminar e apagar a marca?"sv, // pt
        "Terminare ed eliminare il segno?"sv, // it
        "Beëindigen en markering wissen?"sv, // nl
        "Avslutte og slette merket?"sv, // nb
        "Avsluta och ta bort märket?"sv, // sv
        "Lopeta ja poista merkki?"sv, // fi
        "終了してマークを削除しますか？"sv, // ja
        "종료하고 표시를 삭제할까요?"sv, // ko
        "Zakończyć i usunąć znak?"sv, // pl
        "Завершити й видалити мітку?"sv, // uk
        "Bitirip işaret silinsin mi?"sv, // tr
        "إنهاء وحذف العلامة؟"sv, // ar
        "Τέλος και διαγραφή σημείου;"sv, // el
        "结束并删除标记？"sv, // zh
        "پایان و حذف نشانه؟"sv, // fa
        "Завршити и обрисати ознаку?"sv, // sr
        "Ukončit a smazat značku?"sv, // cs
        "Încheiați și ștergeți marcajul?"sv, // ro
        "Befejezi és törli a jelet?"sv, // hu
    },
    {
        "Enter both coordinates"sv, // en
        "Introduce las dos coordenadas"sv, // es
        "Saisissez les deux coordonnées"sv, // fr
        "Введите обе координаты"sv, // ru
        "Beide Koordinaten eingeben"sv, // de
        "Insira as duas coordenadas"sv, // pt
        "Inserisci entrambe le coordinate"sv, // it
        "Voer beide coördinaten in"sv, // nl
        "Oppgi begge koordinatene"sv, // nb
        "Ange båda koordinaterna"sv, // sv
        "Anna molemmat koordinaatit"sv, // fi
        "緯度と経度を入力してください"sv, // ja
        "위도와 경도를 모두 입력하세요"sv, // ko
        "Wpisz obie współrzędne"sv, // pl
        "Введіть обидві координати"sv, // uk
        "İki koordinatı da girin"sv, // tr
        "أدخل الإحداثيين"sv, // ar
        "Εισαγάγετε και τις δύο συντεταγμένες"sv, // el
        "请输入经度和纬度"sv, // zh
        "هر دو مختصات را وارد کنید"sv, // fa
        "Унесите обе координате"sv, // sr
        "Zadejte obě souřadnice"sv, // cs
        "Introduceți ambele coordonate"sv, // ro
        "Adja meg mindkét koordinátát"sv, // hu
    },
    {
        "Enter both distances or select Position unknown"sv, // en
        "Indica ambas distancias o elige Posición desconocida"sv, // es
        "Indiquez les distances ou choisissez Position inconnue."sv, // fr
        "Укажите оба расстояния или выберите «Позиция неизвестна»."sv, // ru
        "Beide Abstände eingeben oder Position unbekannt wählen"sv, // de
        "Indique as distâncias ou escolha Posição desconhecida."sv, // pt
        "Indica le distanze o scegli Posizione ignota."sv, // it
        "Vul beide afstanden in of kies Positie onbekend."sv, // nl
        "Angi avstandene eller velg Ukjent posisjon."sv, // nb
        "Ange avstånden eller välj Okänd position."sv, // sv
        "Anna etäisyydet tai valitse Sijainti tuntematon."sv, // fi
        "両方の距離を入力するか位置不明を選択してください。"sv, // ja
        "두 거리를 입력하거나 위치 모름을 선택하세요."sv, // ko
        "Podaj odległości lub wybierz Nieznana pozycja."sv, // pl
        "Вкажіть відстані або виберіть «Позиція невідома»."sv, // uk
        "Mesafeleri girin veya Konum bilinmiyor seçin."sv, // tr
        "أدخل المسافتين أو اختر الموقع مجهول."sv, // ar
        "Δώστε αποστάσεις ή επιλέξτε Άγνωστη θέση."sv, // el
        "请输入两个距离或选择位置未知。"sv, // zh
        "هر دو فاصله را وارد کنید یا موقعیت نامعلوم را بزنید."sv, // fa
        "Унесите растојања или изаберите Непознат положај."sv, // sr
        "Zadejte vzdálenosti nebo zvolte Poloha neznámá."sv, // cs
        "Introduceți distanțele sau alegeți Poziție necunoscută."sv, // ro
        "Adja meg a távolságokat vagy válassza az Ismeretlen hely lehetőséget."sv, // hu
    },
    {
        "Enter length and beam first"sv, // en
        "Indica primero la eslora y la manga"sv, // es
        "Indiquez la longueur et la largeur."sv, // fr
        "Сначала укажите длину и ширину."sv, // ru
        "Zuerst Länge und Breite eingeben"sv, // de
        "Indique comprimento e boca."sv, // pt
        "Indica lunghezza e larghezza."sv, // it
        "Vul lengte en breedte in."sv, // nl
        "Angi lengde og bredde først."sv, // nb
        "Ange längd och bredd först."sv, // sv
        "Anna ensin pituus ja leveys."sv, // fi
        "先に全長と船幅を入力してください。"sv, // ja
        "먼저 길이와 폭을 입력하세요."sv, // ko
        "Podaj długość i szerokość."sv, // pl
        "Спочатку вкажіть довжину й ширину."sv, // uk
        "Önce boy ve eni girin."sv, // tr
        "أدخل الطول والعرض أولًا."sv, // ar
        "Δώστε πρώτα μήκος και πλάτος."sv, // el
        "请先输入船长和船宽。"sv, // zh
        "ابتدا طول و عرض را وارد کنید."sv, // fa
        "Прво унесите дужину и ширину."sv, // sr
        "Zadejte délku a šířku."sv, // cs
        "Introduceți lungimea și lățimea."sv, // ro
        "Adja meg a hosszt és a szélességet."sv, // hu
    },
    {
        "Enter the length. The rest is estimated."sv, // en
        "Indique la eslora. El resto se estima."sv, // es
        "Indiquez la longueur. Le reste est estimé."sv, // fr
        "Укажите длину. Остальное оценивается."sv, // ru
        "Länge eingeben. Der Rest wird geschätzt."sv, // de
        "Indique o comprimento. O resto é estimado."sv, // pt
        "Indica la lunghezza. Il resto è stimato."sv, // it
        "Vul de lengte in. De rest wordt geschat."sv, // nl
        "Angi lengden. Resten anslås."sv, // nb
        "Ange längden. Resten uppskattas."sv, // sv
        "Anna pituus. Muut arvioidaan."sv, // fi
        "全長を入力すると残りは推定されます。"sv, // ja
        "길이를 입력하면 나머지는 추정됩니다."sv, // ko
        "Podaj długość. Reszta jest szacowana."sv, // pl
        "Укажіть довжину. Решта оцінюється."sv, // uk
        "Boyu girin. Gerisi tahmin edilir."sv, // tr
        "أدخل الطول. تُقدَّر بقية القيم."sv, // ar
        "Δώστε το μήκος. Τα υπόλοιπα εκτιμώνται."sv, // el
        "输入船长，其余自动估算。"sv, // zh
        "طول را وارد کنید. بقیه برآورد می‌شود."sv, // fa
        "Унесите дужину. Остало се процењује."sv, // sr
        "Zadejte délku. Zbytek se odhadne."sv, // cs
        "Introduceți lungimea. Restul se estimează."sv, // ro
        "Adja meg a hosszt. A többi becsült."sv, // hu
    },
    {
        "Estimated. Check before use."sv, // en
        "Estimado. Compruebe antes de usar."sv, // es
        "Estimé. À vérifier avant usage."sv, // fr
        "Оценка. Проверьте перед использованием."sv, // ru
        "Geschätzt. Vor Gebrauch prüfen."sv, // de
        "Estimado. Verifique antes de usar."sv, // pt
        "Stimato. Verificare prima dell’uso."sv, // it
        "Geschat. Controleer vóór gebruik."sv, // nl
        "Anslått. Kontroller før bruk."sv, // nb
        "Uppskattat. Kontrollera före bruk."sv, // sv
        "Arvio. Tarkista ennen käyttöä."sv, // fi
        "推定値です。使用前に確認してください。"sv, // ja
        "추정값입니다. 사용 전에 확인하세요."sv, // ko
        "Szacunek. Sprawdź przed użyciem."sv, // pl
        "Оцінка. Перевірте перед використанням."sv, // uk
        "Tahmini. Kullanmadan önce doğrulayın."sv, // tr
        "قيم تقديرية. تحقّق منها قبل الاستخدام."sv, // ar
        "Εκτίμηση. Ελέγξτε πριν τη χρήση."sv, // el
        "估算值，使用前请核对。"sv, // zh
        "برآوردی است. پیش از استفاده بررسی کنید."sv, // fa
        "Процена. Проверите пре употребе."sv, // sr
        "Odhad. Před použitím ověřte."sv, // cs
        "Estimat. Verificați înainte de utilizare."sv, // ro
        "Becsült érték. Használat előtt ellenőrizze."sv, // hu
    },
    {
        "Europe"sv, // en
        "Europa"sv, // es
        "Europe"sv, // fr
        "Европа"sv, // ru
        "Europa"sv, // de
        "Europa"sv, // pt
        "Europa"sv, // it
        "Europa"sv, // nl
        "Europa"sv, // nb
        "Europa"sv, // sv
        "Eurooppa"sv, // fi
        "ヨーロッパ"sv, // ja
        "유럽"sv, // ko
        "Europa"sv, // pl
        "Європа"sv, // uk
        "Avrupa"sv, // tr
        "أوروبا"sv, // ar
        "Ευρώπη"sv, // el
        "欧洲"sv, // zh
        "اروپا"sv, // fa
        "Европа"sv, // sr
        "Evropa"sv, // cs
        "Europa"sv, // ro
        "Európa"sv, // hu
    },
    {
        "Exit"sv, // en
        "Salir"sv, // es
        "Quitter"sv, // fr
        "Выход"sv, // ru
        "Beenden"sv, // de
        "Sair"sv, // pt
        "Esci"sv, // it
        "Afsluiten"sv, // nl
        "Avslutt"sv, // nb
        "Avsluta"sv, // sv
        "Lopeta"sv, // fi
        "終了"sv, // ja
        "종료"sv, // ko
        "Zakończ"sv, // pl
        "Вихід"sv, // uk
        "Çıkış"sv, // tr
        "خروج"sv, // ar
        "Έξοδος"sv, // el
        "退出"sv, // zh
        "خروج"sv, // fa
        "Излаз"sv, // sr
        "Ukončit"sv, // cs
        "Ieșire"sv, // ro
        "Kilépés"sv, // hu
    },
    {
        "Expired"sv, // en
        "Caducada"sv, // es
        "Expirée"sv, // fr
        "Истекло"sv, // ru
        "Abgelaufen"sv, // de
        "Expirada"sv, // pt
        "Scaduta"sv, // it
        "Verlopen"sv, // nl
        "Utløpt"sv, // nb
        "Utgången"sv, // sv
        "Vanhentunut"sv, // fi
        "期限切れ"sv, // ja
        "만료"sv, // ko
        "Wygasła"sv, // pl
        "Минув строк"sv, // uk
        "Süresi doldu"sv, // tr
        "منتهي"sv, // ar
        "Έληξε"sv, // el
        "已过期"sv, // zh
        "منقضی"sv, // fa
        "Истекло"sv, // sr
        "Vypršelo"sv, // cs
        "Expirat"sv, // ro
        "Lejárt"sv, // hu
    },
    {
        "Export"sv, // en
        "Exportar"sv, // es
        "Exporter"sv, // fr
        "Экспорт"sv, // ru
        "Exportieren"sv, // de
        "Exportar"sv, // pt
        "Esporta"sv, // it
        "Uitvoeren"sv, // nl
        "Eksporter"sv, // nb
        "Exportera"sv, // sv
        "Vie"sv, // fi
        "書出"sv, // ja
        "내보내기"sv, // ko
        "Eksportuj"sv, // pl
        "Експорт"sv, // uk
        "Dışa aktar"sv, // tr
        "تصدير"sv, // ar
        "Εξαγωγή"sv, // el
        "导出"sv, // zh
        "خروجی"sv, // fa
        "Извези"sv, // sr
        "Exportovat"sv, // cs
        "Exportă"sv, // ro
        "Kivitel"sv, // hu
    },
    {
        "External drives"sv, // en
        "Unidades externas"sv, // es
        "Disques externes"sv, // fr
        "Внешние диски"sv, // ru
        "Externe Laufwerke"sv, // de
        "Discos externos"sv, // pt
        "Unità esterne"sv, // it
        "Externe schijven"sv, // nl
        "Eksterne disker"sv, // nb
        "Externa enheter"sv, // sv
        "Ulkoiset asemat"sv, // fi
        "外付けドライブ"sv, // ja
        "외장 드라이브"sv, // ko
        "Dyski zewnętrzne"sv, // pl
        "Зовнішні диски"sv, // uk
        "Harici sürücüler"sv, // tr
        "أقراص خارجية"sv, // ar
        "Εξωτερικοί δίσκοι"sv, // el
        "外接硬盘"sv, // zh
        "درایوهای خارجی"sv, // fa
        "Спољни дискови"sv, // sr
        "Externí disky"sv, // cs
        "Unități externe"sv, // ro
        "Külső meghajtók"sv, // hu
    },
    {
        "FATHOMS"sv, // en
        "BRAZAS"sv, // es
        "BRASSES"sv, // fr
        "САЖЕНИ"sv, // ru
        "FADEN"sv, // de
        "BRAÇAS"sv, // pt
        "BRACCIA"sv, // it
        "VADEM"sv, // nl
        "FAVNER"sv, // nb
        "FAMNAR"sv, // sv
        "SYLET"sv, // fi
        "ファゾム"sv, // ja
        "패덤"sv, // ko
        "SĄŻNIE"sv, // pl
        "САЖНІ"sv, // uk
        "KULAÇ"sv, // tr
        "قامات"sv, // ar
        "ΟΡΓΙΕΣ"sv, // el
        "英寻"sv, // zh
        "فاتوم"sv, // fa
        "ХВАТИ"sv, // sr
        "SÁHY"sv, // cs
        "BRAȚE"sv, // ro
        "ÖL"sv, // hu
    },
    {
        "FEET"sv, // en
        "PIES"sv, // es
        "PIEDS"sv, // fr
        "ФУТЫ"sv, // ru
        "FUSS"sv, // de
        "PÉS"sv, // pt
        "PIEDI"sv, // it
        "VOET"sv, // nl
        "FOT"sv, // nb
        "FOT"sv, // sv
        "JALAT"sv, // fi
        "フィート"sv, // ja
        "피트"sv, // ko
        "STOPY"sv, // pl
        "ФУТИ"sv, // uk
        "AYAK"sv, // tr
        "أقدام"sv, // ar
        "ΠΟΔΙΑ"sv, // el
        "英尺"sv, // zh
        "فوت"sv, // fa
        "СТОПЕ"sv, // sr
        "STOPY"sv, // cs
        "PICIOARE"sv, // ro
        "LÁB"sv, // hu
    },
    {
        "Failed"sv, // en
        "Error"sv, // es
        "Échec"sv, // fr
        "Ошибка"sv, // ru
        "Fehlgeschlagen"sv, // de
        "Falha"sv, // pt
        "Errore"sv, // it
        "Mislukt"sv, // nl
        "Mislyktes"sv, // nb
        "Misslyckades"sv, // sv
        "Epäonnistui"sv, // fi
        "失敗"sv, // ja
        "실패"sv, // ko
        "Błąd"sv, // pl
        "Помилка"sv, // uk
        "Başarısız"sv, // tr
        "فشل"sv, // ar
        "Αποτυχία"sv, // el
        "失败"sv, // zh
        "ناموفق"sv, // fa
        "Неуспешно"sv, // sr
        "Chyba"sv, // cs
        "Eșec"sv, // ro
        "Sikertelen"sv, // hu
    },
    {
        "Fairways"sv, // en
        "Canales"sv, // es
        "Chenaux"sv, // fr
        "Фарватеры"sv, // ru
        "Fahrwasser"sv, // de
        "Canais"sv, // pt
        "Canali"sv, // it
        "Vaargeulen"sv, // nl
        "Farleder"sv, // nb
        "Farleder"sv, // sv
        "Väylät"sv, // fi
        "航路筋"sv, // ja
        "수로"sv, // ko
        "Tory wodne"sv, // pl
        "Фарватери"sv, // uk
        "Kanallar"sv, // tr
        "الممرات"sv, // ar
        "Δίαυλοι"sv, // el
        "航道"sv, // zh
        "آبراه‌ها"sv, // fa
        "Пловни путеви"sv, // sr
        "Plavební dráhy"sv, // cs
        "Șenale"sv, // ro
        "Hajóutak"sv, // hu
    },
    {
        "Fastest"sv, // en
        "Más rápida"sv, // es
        "Plus rapide"sv, // fr
        "Быстрее"sv, // ru
        "Schnellste"sv, // de
        "Mais rápida"sv, // pt
        "Più veloce"sv, // it
        "Snelste"sv, // nl
        "Raskest"sv, // nb
        "Snabbast"sv, // sv
        "Nopein"sv, // fi
        "最速"sv, // ja
        "최단 시간"sv, // ko
        "Najszybsza"sv, // pl
        "Найшвидше"sv, // uk
        "En hızlı"sv, // tr
        "الأسرع"sv, // ar
        "Ταχύτερη"sv, // el
        "最快"sv, // zh
        "سریع‌ترین"sv, // fa
        "Најбрже"sv, // sr
        "Nejrychlejší"sv, // cs
        "Cea mai rapidă"sv, // ro
        "Leggyorsabb"sv, // hu
    },
    {
        "Fewest turns"sv, // en
        "Menos giros"sv, // es
        "Peu de virages"sv, // fr
        "Меньше поворотов"sv, // ru
        "Wenig Kurven"sv, // de
        "Menos curvas"sv, // pt
        "Poche virate"sv, // it
        "Minste bochten"sv, // nl
        "Færrest svinger"sv, // nb
        "Minst svängar"sv, // sv
        "Vähän käännöksiä"sv, // fi
        "変針最少"sv, // ja
        "최소 변침"sv, // ko
        "Mniej zwrotów"sv, // pl
        "Менше поворотів"sv, // uk
        "Az dönüş"sv, // tr
        "أقل انعطافات"sv, // ar
        "Λιγότερες στροφές"sv, // el
        "最少转向"sv, // zh
        "کمترین گردش"sv, // fa
        "Мање скретања"sv, // sr
        "Málo obratů"sv, // cs
        "Mai puține viraje"sv, // ro
        "Kevés forduló"sv, // hu
    },
    {
        "File import"sv, // en
        "Importar archivos"sv, // es
        "Import de fichiers"sv, // fr
        "Импорт файлов"sv, // ru
        "Dateiimport"sv, // de
        "Importação de arquivos"sv, // pt
        "Importazione file"sv, // it
        "Bestanden importeren"sv, // nl
        "Filimport"sv, // nb
        "Filimport"sv, // sv
        "Tiedostojen tuonti"sv, // fi
        "ファイルの読み込み"sv, // ja
        "파일 가져오기"sv, // ko
        "Import plików"sv, // pl
        "Імпорт файлів"sv, // uk
        "Dosya aktarımı"sv, // tr
        "استيراد الملفات"sv, // ar
        "Εισαγωγή αρχείων"sv, // el
        "文件导入"sv, // zh
        "ورود فایل‌ها"sv, // fa
        "Увоз датотека"sv, // sr
        "Import souborů"sv, // cs
        "Import de fișiere"sv, // ro
        "Fájlimport"sv, // hu
    },
    {
        "Filtered"sv, // en
        "Filtrado"sv, // es
        "Filtré"sv, // fr
        "Фильтр"sv, // ru
        "Gefiltert"sv, // de
        "Filtrado"sv, // pt
        "Filtrato"sv, // it
        "Gefilterd"sv, // nl
        "Filtrert"sv, // nb
        "Filtrerat"sv, // sv
        "Suodatettu"sv, // fi
        "絞り込み"sv, // ja
        "필터 적용"sv, // ko
        "Filtr"sv, // pl
        "Фільтр"sv, // uk
        "Filtreli"sv, // tr
        "تصفية"sv, // ar
        "Φίλτρο"sv, // el
        "已筛选"sv, // zh
        "فیلتر شده"sv, // fa
        "Филтер"sv, // sr
        "Filtrováno"sv, // cs
        "Filtrat"sv, // ro
        "Szűrt"sv, // hu
    },
    {
        "Filtering disables composite chart images"sv, // en
        "El filtro desactiva las imágenes compuestas"sv, // es
        "Le filtre désactive les images composites"sv, // fr
        "Фильтр отключает составные изображения карт"sv, // ru
        "Filter deaktiviert zusammengesetzte Kartenbilder"sv, // de
        "O filtro desativa imagens compostas"sv, // pt
        "Il filtro disattiva le immagini composite"sv, // it
        "Filter schakelt samengestelde kaartbeelden uit"sv, // nl
        "Filter slår av sammensatte kartbilder"sv, // nb
        "Filter stänger av sammansatta kartbilder"sv, // sv
        "Suodatus poistaa yhdistelmäkuvat käytöstä"sv, // fi
        "フィルター使用中は合成海図画像が無効です"sv, // ja
        "필터 사용 시 합성 해도 이미지 비활성화"sv, // ko
        "Filtr wyłącza złożone obrazy map"sv, // pl
        "Фільтр вимикає складені зображення карт"sv, // uk
        "Filtre birleşik harita görüntülerini kapatır"sv, // tr
        "توقف التصفية صور الخرائط المركبة"sv, // ar
        "Το φίλτρο απενεργοποιεί τις σύνθετες εικόνες"sv, // el
        "筛选时禁用合成海图图像"sv, // zh
        "فیلتر تصاویر ترکیبی نقشه را غیرفعال می‌کند"sv, // fa
        "Филтер искључује сложене слике карата"sv, // sr
        "Filtr vypne složené mapové obrazy"sv, // cs
        "Filtrul dezactivează imaginile compuse"sv, // ro
        "A szűrés letiltja az összetett térképképeket"sv, // hu
    },
    {
        "Find available chart packs"sv, // en
        "Buscar cartas disponibles"sv, // es
        "Chercher des cartes disponibles"sv, // fr
        "Найти доступные карты"sv, // ru
        "Verfügbare Karten suchen"sv, // de
        "Buscar cartas disponíveis"sv, // pt
        "Cerca carte disponibili"sv, // it
        "Beschikbare kaarten zoeken"sv, // nl
        "Finn tilgjengelige kart"sv, // nb
        "Sök tillgängliga sjökort"sv, // sv
        "Etsi saatavilla olevia karttoja"sv, // fi
        "利用可能な海図を探す"sv, // ja
        "사용 가능한 해도 찾기"sv, // ko
        "Znajdź dostępne mapy"sv, // pl
        "Знайти доступні карти"sv, // uk
        "Mevcut haritaları bul"sv, // tr
        "البحث عن الخرائط المتاحة"sv, // ar
        "Αναζήτηση διαθέσιμων χαρτών"sv, // el
        "查找可用海图"sv, // zh
        "یافتن نقشه‌های موجود"sv, // fa
        "Нађи доступне карте"sv, // sr
        "Najít dostupné mapy"sv, // cs
        "Caută hărți disponibile"sv, // ro
        "Elérhető térképek keresése"sv, // hu
    },
    {
        "Find charts on this device"sv, // en
        "Buscar cartas en este dispositivo"sv, // es
        "Rechercher des cartes sur cet appareil"sv, // fr
        "Найти карты на устройстве"sv, // ru
        "Karten auf diesem Gerät suchen"sv, // de
        "Buscar cartas neste dispositivo"sv, // pt
        "Cerca carte sul dispositivo"sv, // it
        "Kaarten zoeken op dit apparaat"sv, // nl
        "Finn kart på enheten"sv, // nb
        "Sök sjökort på enheten"sv, // sv
        "Etsi karttoja laitteelta"sv, // fi
        "この端末で海図を探す"sv, // ja
        "이 기기에서 해도 찾기"sv, // ko
        "Znajdź mapy na urządzeniu"sv, // pl
        "Знайти карти на пристрої"sv, // uk
        "Bu cihazda harita ara"sv, // tr
        "ابحث عن خرائط على الجهاز"sv, // ar
        "Εύρεση χαρτών στη συσκευή"sv, // el
        "在此设备上查找海图"sv, // zh
        "یافتن نقشه در این دستگاه"sv, // fa
        "Пронађи карте на уређају"sv, // sr
        "Najít mapy v zařízení"sv, // cs
        "Caută hărți pe dispozitiv"sv, // ro
        "Térképek keresése az eszközön"sv, // hu
    },
    {
        "Fishing vessel"sv, // en
        "Pesquero"sv, // es
        "Bateau de pêche"sv, // fr
        "Рыболовное судно"sv, // ru
        "Fischerboot"sv, // de
        "Barco de pesca"sv, // pt
        "Peschereccio"sv, // it
        "Vissersboot"sv, // nl
        "Fiskebåt"sv, // nb
        "Fiskebåt"sv, // sv
        "Kalastusalus"sv, // fi
        "漁船"sv, // ja
        "어선"sv, // ko
        "Kuter rybacki"sv, // pl
        "Рибальське судно"sv, // uk
        "Balıkçı teknesi"sv, // tr
        "قارب صيد"sv, // ar
        "Αλιευτικό"sv, // el
        "渔船"sv, // zh
        "قایق ماهیگیری"sv, // fa
        "Рибарски чамац"sv, // sr
        "Rybářská loď"sv, // cs
        "Barcă de pescuit"sv, // ro
        "Halászhajó"sv, // hu
    },
    {
        "Fix lost"sv, // en
        "Sin posición"sv, // es
        "Sans position"sv, // fr
        "Нет позиции"sv, // ru
        "Kein Fix"sv, // de
        "Sem posição"sv, // pt
        "Posizione persa"sv, // it
        "Geen positie"sv, // nl
        "Uten posisjon"sv, // nb
        "Ingen position"sv, // sv
        "Ei sijaintia"sv, // fi
        "測位不可"sv, // ja
        "위치 없음"sv, // ko
        "Brak pozycji"sv, // pl
        "Немає позиції"sv, // uk
        "Konum yok"sv, // tr
        "الموقع مفقود"sv, // ar
        "Χωρίς θέση"sv, // el
        "定位丢失"sv, // zh
        "بدون موقعیت"sv, // fa
        "Нема позиције"sv, // sr
        "Bez polohy"sv, // cs
        "Fără poziție"sv, // ro
        "Nincs pozíció"sv, // hu
    },
    {
        "Follow vessel"sv, // en
        "Seguir barco"sv, // es
        "Suivre le bateau"sv, // fr
        "Следовать за судном"sv, // ru
        "Schiff folgen"sv, // de
        "Seguir embarcação"sv, // pt
        "Segui imbarcazione"sv, // it
        "Schip volgen"sv, // nl
        "Følg fartøy"sv, // nb
        "Följ fartyg"sv, // sv
        "Seuraa alusta"sv, // fi
        "自船追従"sv, // ja
        "선박 추적"sv, // ko
        "Śledź statek"sv, // pl
        "Стежити за судном"sv, // uk
        "Gemiyi izle"sv, // tr
        "تتبع السفينة"sv, // ar
        "Ακολούθηση σκάφους"sv, // el
        "跟随本船"sv, // zh
        "دنبال کردن شناور"sv, // fa
        "Прати пловило"sv, // sr
        "Sledovat plavidlo"sv, // cs
        "Urmărește nava"sv, // ro
        "Hajó követése"sv, // hu
    },
    {
        "Forward"sv, // en
        "Proa"sv, // es
        "Avant"sv, // fr
        "К носу"sv, // ru
        "Vorne"sv, // de
        "À vante"sv, // pt
        "Verso prua"sv, // it
        "Vooruit"sv, // nl
        "Forover"sv, // nb
        "Förut"sv, // sv
        "Keulaan"sv, // fi
        "前方"sv, // ja
        "앞쪽"sv, // ko
        "Ku dziobowi"sv, // pl
        "До носа"sv, // uk
        "Başa"sv, // tr
        "للأمام"sv, // ar
        "Προς πλώρη"sv, // el
        "向前"sv, // zh
        "به جلو"sv, // fa
        "Ка прамцу"sv, // sr
        "K přídi"sv, // cs
        "Spre prova"sv, // ro
        "Előre"sv, // hu
    },
    {
        "Full"sv, // en
        "Completo"sv, // es
        "Complet"sv, // fr
        "Полная"sv, // ru
        "Vollständig"sv, // de
        "Completo"sv, // pt
        "Completo"sv, // it
        "Volledig"sv, // nl
        "Full"sv, // nb
        "Fullständig"sv, // sv
        "Täysi"sv, // fi
        "すべて"sv, // ja
        "전체"sv, // ko
        "Pełna"sv, // pl
        "Повна"sv, // uk
        "Tam"sv, // tr
        "كاملة"sv, // ar
        "Πλήρης"sv, // el
        "完整"sv, // zh
        "کامل"sv, // fa
        "Пуна"sv, // sr
        "Úplná"sv, // cs
        "Complet"sv, // ro
        "Teljes"sv, // hu
    },
    {
        "Full (inspection)"sv, // en
        "Completa (inspección)"sv, // es
        "Complet (inspection)"sv, // fr
        "Полный (осмотр)"sv, // ru
        "Vollständig (Prüfung)"sv, // de
        "Completo (inspeção)"sv, // pt
        "Completo (ispezione)"sv, // it
        "Volledig (inspectie)"sv, // nl
        "Full (inspeksjon)"sv, // nb
        "Fullständig (granskning)"sv, // sv
        "Täysi (tarkastus)"sv, // fi
        "詳細（調査）"sv, // ja
        "전체 (조사)"sv, // ko
        "Pełny (kontrola)"sv, // pl
        "Повний (огляд)"sv, // uk
        "Tam (inceleme)"sv, // tr
        "كامل (فحص)"sv, // ar
        "Πλήρης (έλεγχος)"sv, // el
        "完整（检查）"sv, // zh
        "کامل (بررسی)"sv, // fa
        "Пун (преглед)"sv, // sr
        "Úplný (kontrola)"sv, // cs
        "Complet (inspecție)"sv, // ro
        "Teljes (vizsgálat)"sv, // hu
    },
    {
        "Full screen"sv, // en
        "Pantalla completa"sv, // es
        "Plein écran"sv, // fr
        "Полный экран"sv, // ru
        "Vollbild"sv, // de
        "Tela cheia"sv, // pt
        "Schermo intero"sv, // it
        "Volledig scherm"sv, // nl
        "Fullskjerm"sv, // nb
        "Helskärm"sv, // sv
        "Koko näyttö"sv, // fi
        "全画面"sv, // ja
        "전체 화면"sv, // ko
        "Pełny ekran"sv, // pl
        "Повний екран"sv, // uk
        "Tam ekran"sv, // tr
        "ملء الشاشة"sv, // ar
        "Πλήρης οθόνη"sv, // el
        "全屏"sv, // zh
        "تمام‌صفحه"sv, // fa
        "Цео екран"sv, // sr
        "Celá obrazovka"sv, // cs
        "Ecran complet"sv, // ro
        "Teljes képernyő"sv, // hu
    },
    {
        "GPS antenna"sv, // en
        "Antena GPS"sv, // es
        "Antenne GPS"sv, // fr
        "Антенна GPS"sv, // ru
        "GPS-Antenne"sv, // de
        "Antena GPS"sv, // pt
        "Antenna GPS"sv, // it
        "GPS-antenne"sv, // nl
        "GPS-antenne"sv, // nb
        "GPS-antenn"sv, // sv
        "GPS-antenni"sv, // fi
        "GPS アンテナ"sv, // ja
        "GPS 안테나"sv, // ko
        "Antena GPS"sv, // pl
        "Антена GPS"sv, // uk
        "GPS anteni"sv, // tr
        "هوائي GPS"sv, // ar
        "Κεραία GPS"sv, // el
        "GPS 天线"sv, // zh
        "آنتن GPS"sv, // fa
        "GPS антена"sv, // sr
        "Anténa GPS"sv, // cs
        "Antena GPS"sv, // ro
        "GPS-antenna"sv, // hu
    },
    {
        "GPS status"sv, // en
        "Estado GPS"sv, // es
        "État GPS"sv, // fr
        "Состояние GPS"sv, // ru
        "GPS-Status"sv, // de
        "Estado GPS"sv, // pt
        "Stato GPS"sv, // it
        "GPS-status"sv, // nl
        "GPS-status"sv, // nb
        "GPS-status"sv, // sv
        "GPS-tila"sv, // fi
        "GPS状態"sv, // ja
        "GPS 상태"sv, // ko
        "Stan GPS"sv, // pl
        "Стан GPS"sv, // uk
        "GPS durumu"sv, // tr
        "حالة GPS"sv, // ar
        "Κατάσταση GPS"sv, // el
        "GPS 状态"sv, // zh
        "وضعیت GPS"sv, // fa
        "Стање GPS"sv, // sr
        "Stav GPS"sv, // cs
        "Stare GPS"sv, // ro
        "GPS-állapot"sv, // hu
    },
    {
        "Geographic information"sv, // en
        "Información geográfica"sv, // es
        "Informations géographiques"sv, // fr
        "Географические сведения"sv, // ru
        "Geoinformationen"sv, // de
        "Informações geográficas"sv, // pt
        "Informazioni geografiche"sv, // it
        "Geografische informatie"sv, // nl
        "Geografisk informasjon"sv, // nb
        "Geografisk information"sv, // sv
        "Paikkatiedot"sv, // fi
        "地理情報"sv, // ja
        "지리 정보"sv, // ko
        "Informacje geograficzne"sv, // pl
        "Географічні дані"sv, // uk
        "Coğrafi bilgiler"sv, // tr
        "معلومات جغرافية"sv, // ar
        "Γεωγραφικές πληροφορίες"sv, // el
        "地理信息"sv, // zh
        "اطلاعات جغرافیایی"sv, // fa
        "Географски подаци"sv, // sr
        "Zeměpisné informace"sv, // cs
        "Informații geografice"sv, // ro
        "Földrajzi adatok"sv, // hu
    },
    {
        "Geographic labels"sv, // en
        "Nombres geográficos"sv, // es
        "Noms géographiques"sv, // fr
        "Географические названия"sv, // ru
        "Ortsnamen"sv, // de
        "Nomes geográficos"sv, // pt
        "Nomi geografici"sv, // it
        "Plaatsnamen"sv, // nl
        "Stedsnavn"sv, // nb
        "Ortnamn"sv, // sv
        "Paikannimet"sv, // fi
        "地名"sv, // ja
        "지명"sv, // ko
        "Nazwy geograficzne"sv, // pl
        "Географічні назви"sv, // uk
        "Yer adları"sv, // tr
        "الأسماء الجغرافية"sv, // ar
        "Τοπωνύμια"sv, // el
        "地名"sv, // zh
        "نام‌های جغرافیایی"sv, // fa
        "Географски називи"sv, // sr
        "Místní názvy"sv, // cs
        "Nume geografice"sv, // ro
        "Földrajzi nevek"sv, // hu
    },
    {
        "German inland (ELWIS)"sv, // en
        "Interior Alemania (ELWIS)"sv, // es
        "Fluvial Allemagne (ELWIS)"sv, // fr
        "Реки Германии (ELWIS)"sv, // ru
        "Deutschland Binnen (ELWIS)"sv, // de
        "Interior Alemanha (ELWIS)"sv, // pt
        "Acque interne tedesche (ELWIS)"sv, // it
        "Binnenwater Duitsland (ELWIS)"sv, // nl
        "Tyskland innland (ELWIS)"sv, // nb
        "Tyskland inland (ELWIS)"sv, // sv
        "Saksan sisävedet (ELWIS)"sv, // fi
        "ドイツ内水面 (ELWIS)"sv, // ja
        "독일 내륙 (ELWIS)"sv, // ko
        "Śródlądowe Niemcy (ELWIS)"sv, // pl
        "Річки Німеччини (ELWIS)"sv, // uk
        "Almanya iç suları (ELWIS)"sv, // tr
        "مياه ألمانيا الداخلية (ELWIS)"sv, // ar
        "Ποτάμια Γερμανίας (ELWIS)"sv, // el
        "德国内河 (ELWIS)"sv, // zh
        "آب‌های داخلی آلمان (ELWIS)"sv, // fa
        "Реке Немачке (ELWIS)"sv, // sr
        "Řeky Německa (ELWIS)"sv, // cs
        "Ape interne Germania (ELWIS)"sv, // ro
        "Német belvizek (ELWIS)"sv, // hu
    },
    {
        "Guidance"sv, // en
        "Guía"sv, // es
        "Guidage"sv, // fr
        "Проводка"sv, // ru
        "Führung"sv, // de
        "Guia"sv, // pt
        "Guida"sv, // it
        "Begeleiding"sv, // nl
        "Veiledning"sv, // nb
        "Vägledning"sv, // sv
        "Opastus"sv, // fi
        "航路案内"sv, // ja
        "안내"sv, // ko
        "Nawigacja"sv, // pl
        "Ведення"sv, // uk
        "Kılavuz"sv, // tr
        "الإرشاد"sv, // ar
        "Καθοδήγηση"sv, // el
        "导航"sv, // zh
        "راهبری"sv, // fa
        "Вођење"sv, // sr
        "Navigace"sv, // cs
        "Ghidare"sv, // ro
        "Vezetés"sv, // hu
    },
    {
        "Heading line"sv, // en
        "Línea de rumbo"sv, // es
        "Ligne de cap"sv, // fr
        "Линия курса"sv, // ru
        "Kurslinie"sv, // de
        "Linha de rumo"sv, // pt
        "Linea di prua"sv, // it
        "Koerslijn"sv, // nl
        "Kurslinje"sv, // nb
        "Kurslinje"sv, // sv
        "Keulaviiva"sv, // fi
        "船首線"sv, // ja
        "선수선"sv, // ko
        "Linia kursu"sv, // pl
        "Лінія курсу"sv, // uk
        "Pruva çizgisi"sv, // tr
        "خط الاتجاه"sv, // ar
        "Γραμμή πλώρης"sv, // el
        "船首线"sv, // zh
        "خط جهت"sv, // fa
        "Линија курса"sv, // sr
        "Čára kurzu"sv, // cs
        "Linie de cap"sv, // ro
        "Orrvonal"sv, // hu
    },
    {
        "Height ±"sv, // en
        "Altura ±"sv, // es
        "Hauteur ±"sv, // fr
        "Высота ±"sv, // ru
        "Höhe ±"sv, // de
        "Altura ±"sv, // pt
        "Altezza ±"sv, // it
        "Hoogte ±"sv, // nl
        "Høyde ±"sv, // nb
        "Höjd ±"sv, // sv
        "Korkeus ±"sv, // fi
        "高さ ±"sv, // ja
        "높이 ±"sv, // ko
        "Wysokość ±"sv, // pl
        "Висота ±"sv, // uk
        "Yükseklik ±"sv, // tr
        "الارتفاع ±"sv, // ar
        "Ύψος ±"sv, // el
        "高度 ±"sv, // zh
        "ارتفاع ±"sv, // fa
        "Висина ±"sv, // sr
        "Výška ±"sv, // cs
        "Înălțime ±"sv, // ro
        "Magasság ±"sv, // hu
    },
    {
        "Hidden"sv, // en
        "Oculta"sv, // es
        "Masqué"sv, // fr
        "Скрыт"sv, // ru
        "Versteckt"sv, // de
        "Oculta"sv, // pt
        "Nascosto"sv, // it
        "Verborgen"sv, // nl
        "Skjult"sv, // nb
        "Dolt"sv, // sv
        "Piilossa"sv, // fi
        "非表示"sv, // ja
        "숨김"sv, // ko
        "Ukryta"sv, // pl
        "Сховано"sv, // uk
        "Gizli"sv, // tr
        "مخفية"sv, // ar
        "Κρυφό"sv, // el
        "隐藏"sv, // zh
        "پنهان"sv, // fa
        "Скривен"sv, // sr
        "Skrytá"sv, // cs
        "Ascuns"sv, // ro
        "Rejtett"sv, // hu
    },
    {
        "Hidden charts"sv, // en
        "Cartas ocultas"sv, // es
        "Cartes masquées"sv, // fr
        "Скрытые карты"sv, // ru
        "Verborgene Karten"sv, // de
        "Cartas ocultas"sv, // pt
        "Carte nascoste"sv, // it
        "Verborgen kaarten"sv, // nl
        "Skjulte kart"sv, // nb
        "Dolda sjökort"sv, // sv
        "Piilotetut kartat"sv, // fi
        "非表示の海図"sv, // ja
        "숨긴 해도"sv, // ko
        "Ukryte mapy"sv, // pl
        "Приховані карти"sv, // uk
        "Gizli haritalar"sv, // tr
        "الخرائط المخفية"sv, // ar
        "Κρυφοί χάρτες"sv, // el
        "已隐藏海图"sv, // zh
        "نقشه‌های پنهان"sv, // fa
        "Скривене карте"sv, // sr
        "Skryté mapy"sv, // cs
        "Hărți ascunse"sv, // ro
        "Rejtett térképek"sv, // hu
    },
    {
        "Hide"sv, // en
        "Ocultar"sv, // es
        "Masquer"sv, // fr
        "Скрыть"sv, // ru
        "Verbergen"sv, // de
        "Ocultar"sv, // pt
        "Nascondi"sv, // it
        "Verbergen"sv, // nl
        "Skjul"sv, // nb
        "Dölj"sv, // sv
        "Piilota"sv, // fi
        "隠す"sv, // ja
        "숨기기"sv, // ko
        "Ukryj"sv, // pl
        "Сховати"sv, // uk
        "Gizle"sv, // tr
        "إخفاء"sv, // ar
        "Απόκρυψη"sv, // el
        "隐藏"sv, // zh
        "پنهان"sv, // fa
        "Сакриј"sv, // sr
        "Skrýt"sv, // cs
        "Ascunde"sv, // ro
        "Elrejt"sv, // hu
    },
    {
        "High"sv, // en
        "Pleamar"sv, // es
        "Pleine mer"sv, // fr
        "Полная вода"sv, // ru
        "Hochwasser"sv, // de
        "Preamar"sv, // pt
        "Alta"sv, // it
        "Hoog"sv, // nl
        "Flo"sv, // nb
        "Högvatten"sv, // sv
        "Ylävesi"sv, // fi
        "満潮"sv, // ja
        "만조"sv, // ko
        "Przypływ"sv, // pl
        "Повна вода"sv, // uk
        "Yüksek"sv, // tr
        "المد"sv, // ar
        "Πλήμμη"sv, // el
        "高潮"sv, // zh
        "مد"sv, // fa
        "Плима"sv, // sr
        "Příliv"sv, // cs
        "Flux"sv, // ro
        "Dagály"sv, // hu
    },
    {
        "Hold for details"sv, // en
        "Mantén para ver detalles"sv, // es
        "Appui long pour les détails"sv, // fr
        "Удерживайте для подробностей"sv, // ru
        "Für Details halten"sv, // de
        "Segure para ver detalhes"sv, // pt
        "Tieni premuto per i dettagli"sv, // it
        "Houd ingedrukt voor details"sv, // nl
        "Hold inne for detaljer"sv, // nb
        "Håll inne för detaljer"sv, // sv
        "Näytä tiedot painamalla pitkään"sv, // fi
        "長押しで詳細を表示"sv, // ja
        "길게 눌러 세부 정보 보기"sv, // ko
        "Przytrzymaj, aby zobaczyć szczegóły"sv, // pl
        "Утримуйте для подробиць"sv, // uk
        "Ayrıntılar için basılı tutun"sv, // tr
        "اضغط مطولًا للتفاصيل"sv, // ar
        "Κρατήστε για λεπτομέρειες"sv, // el
        "长按查看详情"sv, // zh
        "برای جزئیات نگه دارید"sv, // fa
        "Задржите за детаље"sv, // sr
        "Podržením zobrazíte podrobnosti"sv, // cs
        "Țineți apăsat pentru detalii"sv, // ro
        "Tartsa nyomva a részletekért"sv, // hu
    },
    {
        "Hold for options"sv, // en
        "Mantenga pulsado para ver opciones"sv, // es
        "Appui long pour les options"sv, // fr
        "Удерживайте для настроек"sv, // ru
        "Halten für Optionen"sv, // de
        "Mantenha pressionado para opções"sv, // pt
        "Tenere premuto per le opzioni"sv, // it
        "Ingedrukt houden voor opties"sv, // nl
        "Hold for valg"sv, // nb
        "Håll för alternativ"sv, // sv
        "Valinnat pitkällä painalluksella"sv, // fi
        "長押しでオプションを表示"sv, // ja
        "길게 눌러 옵션 표시"sv, // ko
        "Przytrzymaj, aby zobaczyć opcje"sv, // pl
        "Утримуйте для параметрів"sv, // uk
        "Seçenekler için basılı tutun"sv, // tr
        "اضغط مطولاً للخيارات"sv, // ar
        "Πατήστε παρατεταμένα για επιλογές"sv, // el
        "长按查看选项"sv, // zh
        "برای گزینه‌ها نگه دارید"sv, // fa
        "Задржите за опције"sv, // sr
        "Pro možnosti podržte"sv, // cs
        "Țineți apăsat pentru opțiuni"sv, // ro
        "Tartsa nyomva a beállításokhoz"sv, // hu
    },
    {
        "Hold or right-click for options"sv, // en
        "Mantenga pulsado o haga clic derecho para ver opciones"sv, // es
        "Appui long ou clic droit pour les options"sv, // fr
        "Удерживайте или нажмите правой кнопкой для настроек"sv, // ru
        "Halten oder Rechtsklick für Optionen"sv, // de
        "Mantenha pressionado ou clique com o botão direito"sv, // pt
        "Tenere premuto o fare clic destro per le opzioni"sv, // it
        "Ingedrukt houden of rechtsklikken voor opties"sv, // nl
        "Hold eller høyreklikk for valg"sv, // nb
        "Håll eller högerklicka för alternativ"sv, // sv
        "Valinnat pitkällä tai oikealla painalluksella"sv, // fi
        "長押しまたは右クリックでオプションを表示"sv, // ja
        "길게 누르거나 우클릭하여 옵션 표시"sv, // ko
        "Przytrzymaj lub kliknij prawym przyciskiem po opcje"sv, // pl
        "Утримуйте або клацніть правою кнопкою для параметрів"sv, // uk
        "Seçenekler için basılı tutun veya sağ tıklayın"sv, // tr
        "اضغط مطولاً أو انقر بالزر الأيمن للخيارات"sv, // ar
        "Πατήστε παρατεταμένα ή κάντε δεξί κλικ για επιλογές"sv, // el
        "长按或右键查看选项"sv, // zh
        "برای گزینه‌ها نگه دارید یا راست کلیک کنید"sv, // fa
        "Задржите или кликните десним тастером за опције"sv, // sr
        "Pro možnosti podržte nebo klikněte pravým tlačítkem"sv, // cs
        "Țineți apăsat sau clic dreapta pentru opțiuni"sv, // ro
        "Tartsa nyomva vagy kattintson jobb gombbal a beállításokhoz"sv, // hu
    },
    {
        "Home folder"sv, // en
        "Carpeta personal"sv, // es
        "Dossier personnel"sv, // fr
        "Домашняя папка"sv, // ru
        "Persönlicher Ordner"sv, // de
        "Pasta pessoal"sv, // pt
        "Cartella personale"sv, // it
        "Persoonlijke map"sv, // nl
        "Hjemmemappe"sv, // nb
        "Hemmapp"sv, // sv
        "Kotikansio"sv, // fi
        "ホームフォルダー"sv, // ja
        "홈 폴더"sv, // ko
        "Folder domowy"sv, // pl
        "Домашня тека"sv, // uk
        "Ana klasör"sv, // tr
        "المجلد الرئيسي"sv, // ar
        "Προσωπικός φάκελος"sv, // el
        "主文件夹"sv, // zh
        "پوشه خانگی"sv, // fa
        "Лична фасцикла"sv, // sr
        "Domovská složka"sv, // cs
        "Dosar personal"sv, // ro
        "Saját mappa"sv, // hu
    },
    {
        "Home port"sv, // en
        "Puerto base"sv, // es
        "Port d’attache"sv, // fr
        "Порт приписки"sv, // ru
        "Heimathafen"sv, // de
        "Porto de origem"sv, // pt
        "Porto di base"sv, // it
        "Thuishaven"sv, // nl
        "Hjemmehavn"sv, // nb
        "Hemmahamn"sv, // sv
        "Kotisatama"sv, // fi
        "母港"sv, // ja
        "모항"sv, // ko
        "Port macierzysty"sv, // pl
        "Порт приписки"sv, // uk
        "Bağlama limanı"sv, // tr
        "ميناء الانطلاق"sv, // ar
        "Λιμένας βάσης"sv, // el
        "母港"sv, // zh
        "بندر مبدأ"sv, // fa
        "Матична лука"sv, // sr
        "Domovský přístav"sv, // cs
        "Port de bază"sv, // ro
        "Honos kikötő"sv, // hu
    },
    {
        "Hull"sv, // en
        "Casco"sv, // es
        "Coque"sv, // fr
        "Корпус"sv, // ru
        "Rumpf"sv, // de
        "Casco"sv, // pt
        "Scafo"sv, // it
        "Romp"sv, // nl
        "Skrog"sv, // nb
        "Skrov"sv, // sv
        "Runko"sv, // fi
        "船体"sv, // ja
        "선체"sv, // ko
        "Kadłub"sv, // pl
        "Корпус"sv, // uk
        "Gövde"sv, // tr
        "الهيكل"sv, // ar
        "Γάστρα"sv, // el
        "船体"sv, // zh
        "بدنه"sv, // fa
        "Труп"sv, // sr
        "Trup"sv, // cs
        "Cocă"sv, // ro
        "Hajótest"sv, // hu
    },
    {
        "I accept the NOAA ENC terms"sv, // en
        "Acepto las condiciones de NOAA ENC"sv, // es
        "J’accepte les conditions NOAA ENC"sv, // fr
        "Принимаю условия NOAA ENC"sv, // ru
        "Ich akzeptiere die NOAA-ENC-Bedingungen"sv, // de
        "Aceito os termos NOAA ENC"sv, // pt
        "Accetto le condizioni NOAA ENC"sv, // it
        "Ik aanvaard de NOAA ENC-voorwaarden"sv, // nl
        "Jeg godtar NOAA ENC-vilkårene"sv, // nb
        "Jag godkänner NOAA:s ENC-villkor"sv, // sv
        "Hyväksyn NOAA ENC -ehdot"sv, // fi
        "NOAA ENCの規約に同意します"sv, // ja
        "NOAA ENC 약관에 동의합니다"sv, // ko
        "Akceptuję warunki NOAA ENC"sv, // pl
        "Приймаю умови NOAA ENC"sv, // uk
        "NOAA ENC koşullarını kabul ediyorum"sv, // tr
        "أوافق على شروط NOAA ENC"sv, // ar
        "Δέχομαι τους όρους NOAA ENC"sv, // el
        "我接受 NOAA ENC 条款"sv, // zh
        "شرایط NOAA ENC را می‌پذیرم"sv, // fa
        "Прихватам услове NOAA ENC"sv, // sr
        "Souhlasím s podmínkami NOAA ENC"sv, // cs
        "Accept condițiile NOAA ENC"sv, // ro
        "Elfogadom a NOAA ENC feltételeit"sv, // hu
    },
    {
        "Import"sv, // en
        "Importar"sv, // es
        "Importer"sv, // fr
        "Импорт"sv, // ru
        "Importieren"sv, // de
        "Importar"sv, // pt
        "Importa"sv, // it
        "Invoeren"sv, // nl
        "Importer"sv, // nb
        "Importera"sv, // sv
        "Tuo"sv, // fi
        "読込"sv, // ja
        "가져오기"sv, // ko
        "Importuj"sv, // pl
        "Імпорт"sv, // uk
        "İçe aktar"sv, // tr
        "استيراد"sv, // ar
        "Εισαγωγή"sv, // el
        "导入"sv, // zh
        "ورود"sv, // fa
        "Увези"sv, // sr
        "Importovat"sv, // cs
        "Importă"sv, // ro
        "Beolvasás"sv, // hu
    },
    {
        "Import from files"sv, // en
        "Importar archivos"sv, // es
        "Importer des fichiers"sv, // fr
        "Импорт из файлов"sv, // ru
        "Dateien importieren"sv, // de
        "Importar arquivos"sv, // pt
        "Importa da file"sv, // it
        "Uit bestanden importeren"sv, // nl
        "Importer fra filer"sv, // nb
        "Importera från filer"sv, // sv
        "Tuo tiedostoista"sv, // fi
        "ファイルから読み込む"sv, // ja
        "파일에서 가져오기"sv, // ko
        "Importuj z plików"sv, // pl
        "Імпортувати з файлів"sv, // uk
        "Dosyadan içe aktar"sv, // tr
        "استيراد من ملفات"sv, // ar
        "Εισαγωγή από αρχεία"sv, // el
        "从文件导入"sv, // zh
        "ورود از فایل"sv, // fa
        "Увези из датотека"sv, // sr
        "Importovat ze souborů"sv, // cs
        "Importă din fișiere"sv, // ro
        "Importálás fájlból"sv, // hu
    },
    {
        "In view"sv, // en
        "En vista"sv, // es
        "Affiché"sv, // fr
        "На экране"sv, // ru
        "Im Bild"sv, // de
        "Em vista"sv, // pt
        "In vista"sv, // it
        "In beeld"sv, // nl
        "I bildet"sv, // nb
        "I bild"sv, // sv
        "Näkyvissä"sv, // fi
        "表示中"sv, // ja
        "화면 내"sv, // ko
        "W widoku"sv, // pl
        "На екрані"sv, // uk
        "Ekranda"sv, // tr
        "معروض"sv, // ar
        "Σε προβολή"sv, // el
        "视图中"sv, // zh
        "در دید"sv, // fa
        "На екрану"sv, // sr
        "V záběru"sv, // cs
        "În vedere"sv, // ro
        "Látható"sv, // hu
    },
    {
        "Include 3D relief"sv, // en
        "Incluir relieve 3D"sv, // es
        "Inclure le relief 3D"sv, // fr
        "Добавлять рельеф 3D"sv, // ru
        "3D-Relief hinzufügen"sv, // de
        "Incluir relevo 3D"sv, // pt
        "Includi rilievo 3D"sv, // it
        "3D-reliëf toevoegen"sv, // nl
        "Ta med 3D-relieff"sv, // nb
        "Ta med 3D-relief"sv, // sv
        "Sisällytä 3D-maasto"sv, // fi
        "3D地形を含める"sv, // ja
        "3D 지형 포함"sv, // ko
        "Dołącz rzeźbę 3D"sv, // pl
        "Додавати рельєф 3D"sv, // uk
        "3B yer şekillerini ekle"sv, // tr
        "تضمين التضاريس ثلاثية الأبعاد"sv, // ar
        "Προσθήκη ανάγλυφου 3D"sv, // el
        "包含三维地形"sv, // zh
        "افزودن ناهمواری‌های سه‌بعدی"sv, // fa
        "Додај 3Д рељеф"sv, // sr
        "Přidat 3D reliéf"sv, // cs
        "Include relieful 3D"sv, // ro
        "3D domborzat hozzáadása"sv, // hu
    },
    {
        "Incomplete data"sv, // en
        "Faltan datos"sv, // es
        "Données incomplètes"sv, // fr
        "Мало данных"sv, // ru
        "Datenlücke"sv, // de
        "Faltam dados"sv, // pt
        "Dati incompleti"sv, // it
        "Onvolledige data"sv, // nl
        "Mangler data"sv, // nb
        "Data saknas"sv, // sv
        "Tietoja puuttuu"sv, // fi
        "資料不足"sv, // ja
        "자료 부족"sv, // ko
        "Brak danych"sv, // pl
        "Бракує даних"sv, // uk
        "Eksik veri"sv, // tr
        "بيانات ناقصة"sv, // ar
        "Ελλιπή στοιχεία"sv, // el
        "数据不足"sv, // zh
        "داده ناقص"sv, // fa
        "Недостају подаци"sv, // sr
        "Chybí data"sv, // cs
        "Date lipsă"sv, // ro
        "Hiányos adatok"sv, // hu
    },
    {
        "Initial"sv, // en
        "Inicial"sv, // es
        "Initial"sv, // fr
        "Начальный"sv, // ru
        "Anfang"sv, // de
        "Inicial"sv, // pt
        "Iniziale"sv, // it
        "Begin"sv, // nl
        "Start"sv, // nb
        "Start"sv, // sv
        "Alku"sv, // fi
        "出発方位"sv, // ja
        "출발"sv, // ko
        "Początkowy"sv, // pl
        "Початковий"sv, // uk
        "Başlangıç"sv, // tr
        "البداية"sv, // ar
        "Αρχική"sv, // el
        "起始方位"sv, // zh
        "آغازین"sv, // fa
        "Почетни"sv, // sr
        "Počáteční"sv, // cs
        "Inițial"sv, // ro
        "Kezdő"sv, // hu
    },
    {
        "Inland vessel"sv, // en
        "Barco fluvial"sv, // es
        "Bateau fluvial"sv, // fr
        "Речное судно"sv, // ru
        "Binnenschiff"sv, // de
        "Barco fluvial"sv, // pt
        "Imbarcazione fluviale"sv, // it
        "Binnenvaartschip"sv, // nl
        "Elvebåt"sv, // nb
        "Flodbåt"sv, // sv
        "Jokialus"sv, // fi
        "河川船"sv, // ja
        "내륙 수로선"sv, // ko
        "Statek śródlądowy"sv, // pl
        "Річкове судно"sv, // uk
        "İç su teknesi"sv, // tr
        "قارب نهري"sv, // ar
        "Ποταμόπλοιο"sv, // el
        "内河船"sv, // zh
        "قایق رودخانه‌ای"sv, // fa
        "Речни брод"sv, // sr
        "Říční loď"sv, // cs
        "Navă fluvială"sv, // ro
        "Folyami hajó"sv, // hu
    },
    {
        "Inland water"sv, // en
        "Aguas interiores"sv, // es
        "Eaux intérieures"sv, // fr
        "Внутренние воды"sv, // ru
        "Binnengewässer"sv, // de
        "Águas interiores"sv, // pt
        "Acque interne"sv, // it
        "Binnenwater"sv, // nl
        "Innlandsvann"sv, // nb
        "Inlandsvatten"sv, // sv
        "Sisävedet"sv, // fi
        "内陸水域"sv, // ja
        "내륙 수역"sv, // ko
        "Wody śródlądowe"sv, // pl
        "Внутрішні води"sv, // uk
        "İç sular"sv, // tr
        "المياه الداخلية"sv, // ar
        "Εσωτερικά ύδατα"sv, // el
        "内陆水域"sv, // zh
        "آب‌های داخلی"sv, // fa
        "Унутрашње воде"sv, // sr
        "Vnitrozemské vody"sv, // cs
        "Ape interioare"sv, // ro
        "Belvizek"sv, // hu
    },
    {
        "Insert"sv, // en
        "Insertar"sv, // es
        "Insérer"sv, // fr
        "Вставить"sv, // ru
        "Einfügen"sv, // de
        "Inserir"sv, // pt
        "Inserisci"sv, // it
        "Invoegen"sv, // nl
        "Sett inn"sv, // nb
        "Infoga"sv, // sv
        "Lisää"sv, // fi
        "挿入"sv, // ja
        "삽입"sv, // ko
        "Wstaw"sv, // pl
        "Вставити"sv, // uk
        "Ekle"sv, // tr
        "إدراج"sv, // ar
        "Εισαγωγή"sv, // el
        "插入"sv, // zh
        "درج"sv, // fa
        "Уметни"sv, // sr
        "Vložit"sv, // cs
        "Inserează"sv, // ro
        "Beszúrás"sv, // hu
    },
    {
        "Inspect"sv, // en
        "Examinar"sv, // es
        "Examiner"sv, // fr
        "Осмотр"sv, // ru
        "Prüfen"sv, // de
        "Inspecionar"sv, // pt
        "Ispeziona"sv, // it
        "Inspectie"sv, // nl
        "Undersøk"sv, // nb
        "Granska"sv, // sv
        "Tutki"sv, // fi
        "調べる"sv, // ja
        "조사"sv, // ko
        "Zbadaj"sv, // pl
        "Огляд"sv, // uk
        "İncele"sv, // tr
        "فحص"sv, // ar
        "Έλεγχος"sv, // el
        "查看"sv, // zh
        "بررسی"sv, // fa
        "Преглед"sv, // sr
        "Prověřit"sv, // cs
        "Verifică"sv, // ro
        "Vizsgálat"sv, // hu
    },
    {
        "Inspecting…"sv, // en
        "Examinando…"sv, // es
        "Examen…"sv, // fr
        "Осмотр…"sv, // ru
        "Prüfung…"sv, // de
        "Inspecionando…"sv, // pt
        "Ispezione…"sv, // it
        "Inspectie…"sv, // nl
        "Undersøker…"sv, // nb
        "Granskar…"sv, // sv
        "Tutkitaan…"sv, // fi
        "調査中…"sv, // ja
        "조사 중…"sv, // ko
        "Badanie…"sv, // pl
        "Огляд…"sv, // uk
        "İnceleniyor…"sv, // tr
        "جار الفحص…"sv, // ar
        "Έλεγχος…"sv, // el
        "检查中…"sv, // zh
        "در حال بررسی…"sv, // fa
        "Преглед…"sv, // sr
        "Kontrola…"sv, // cs
        "Verificare…"sv, // ro
        "Vizsgálat…"sv, // hu
    },
    {
        "Install"sv, // en
        "Instalar"sv, // es
        "Installer"sv, // fr
        "Установить"sv, // ru
        "Installieren"sv, // de
        "Instalar"sv, // pt
        "Installa"sv, // it
        "Installeren"sv, // nl
        "Installer"sv, // nb
        "Installera"sv, // sv
        "Asenna"sv, // fi
        "インストール"sv, // ja
        "설치"sv, // ko
        "Instaluj"sv, // pl
        "Встановити"sv, // uk
        "Kur"sv, // tr
        "تثبيت"sv, // ar
        "Εγκατάσταση"sv, // el
        "安装"sv, // zh
        "نصب"sv, // fa
        "Инсталирај"sv, // sr
        "Instalovat"sv, // cs
        "Instalare"sv, // ro
        "Telepítés"sv, // hu
    },
    {
        "Installation details"sv, // en
        "Detalles de instalación"sv, // es
        "Détails de l’installation"sv, // fr
        "Сведения об установке"sv, // ru
        "Installationsdetails"sv, // de
        "Detalhes da instalação"sv, // pt
        "Dettagli installazione"sv, // it
        "Installatiegegevens"sv, // nl
        "Installasjonsdetaljer"sv, // nb
        "Installationsdetaljer"sv, // sv
        "Asennuksen tiedot"sv, // fi
        "インストールの詳細"sv, // ja
        "설치 세부 정보"sv, // ko
        "Szczegóły instalacji"sv, // pl
        "Подробиці встановлення"sv, // uk
        "Kurulum ayrıntıları"sv, // tr
        "تفاصيل التثبيت"sv, // ar
        "Στοιχεία εγκατάστασης"sv, // el
        "安装详情"sv, // zh
        "جزئیات نصب"sv, // fa
        "Детаљи инсталације"sv, // sr
        "Podrobnosti instalace"sv, // cs
        "Detalii instalare"sv, // ro
        "Telepítés részletei"sv, // hu
    },
    {
        "Installation review"sv, // en
        "Revisar instalación"sv, // es
        "Avant l’installation"sv, // fr
        "Перед установкой"sv, // ru
        "Installation prüfen"sv, // de
        "Revisar instalação"sv, // pt
        "Riepilogo installazione"sv, // it
        "Installatieoverzicht"sv, // nl
        "Se over installasjonen"sv, // nb
        "Granska installationen"sv, // sv
        "Asennuksen yhteenveto"sv, // fi
        "インストール内容の確認"sv, // ja
        "설치 내용 확인"sv, // ko
        "Podsumowanie instalacji"sv, // pl
        "Перед установленням"sv, // uk
        "Kurulum özeti"sv, // tr
        "مراجعة التثبيت"sv, // ar
        "Έλεγχος εγκατάστασης"sv, // el
        "确认安装内容"sv, // zh
        "بازبینی نصب"sv, // fa
        "Преглед инсталације"sv, // sr
        "Přehled instalace"sv, // cs
        "Verifică instalarea"sv, // ro
        "Telepítés áttekintése"sv, // hu
    },
    {
        "Installation stopped. Check storage and retry."sv, // en
        "Instalación detenida. Revisa el disco."sv, // es
        "Installation arrêtée. Vérifiez le disque et réessayez."sv, // fr
        "Установка остановлена. Проверьте диск и повторите."sv, // ru
        "Installation gestoppt. Speicher prüfen."sv, // de
        "Instalação parada. Verifique o disco e tente de novo."sv, // pt
        "Installazione interrotta. Controlla il disco e riprova."sv, // it
        "Installatie gestopt. Controleer de schijf en probeer opnieuw."sv, // nl
        "Installasjonen stoppet. Sjekk disken og prøv igjen."sv, // nb
        "Installationen stoppades. Kontrollera disken och försök igen."sv, // sv
        "Asennus pysähtyi. Tarkista asema ja yritä uudelleen."sv, // fi
        "インストール停止。保存先を確認して再試行してください。"sv, // ja
        "설치 중단. 저장소를 확인하고 다시 시도하세요."sv, // ko
        "Instalacja zatrzymana. Sprawdź dysk i spróbuj ponownie."sv, // pl
        "Встановлення зупинено. Перевірте диск і повторіть."sv, // uk
        "Kurulum durdu. Diski kontrol edip tekrar deneyin."sv, // tr
        "توقف التثبيت. افحص القرص وحاول ثانية."sv, // ar
        "Η εγκατάσταση σταμάτησε. Ελέγξτε τον δίσκο και δοκιμάστε ξανά."sv, // el
        "安装已停止。请检查存储设备并重试。"sv, // zh
        "نصب متوقف شد. دیسک را بررسی و دوباره تلاش کنید."sv, // fa
        "Инсталација заустављена. Проверите диск и покушајте поново."sv, // sr
        "Instalace zastavena. Zkontrolujte disk a zkuste to znovu."sv, // cs
        "Instalare oprită. Verificați discul și reîncercați."sv, // ro
        "A telepítés leállt. Ellenőrizze a meghajtót és próbálja újra."sv, // hu
    },
    {
        "Installed"sv, // en
        "Instalado"sv, // es
        "Installé"sv, // fr
        "Установлено"sv, // ru
        "Installiert"sv, // de
        "Instalado"sv, // pt
        "Installato"sv, // it
        "Geïnstalleerd"sv, // nl
        "Installert"sv, // nb
        "Installerat"sv, // sv
        "Asennettu"sv, // fi
        "インストール済み"sv, // ja
        "설치됨"sv, // ko
        "Zainstalowano"sv, // pl
        "Встановлено"sv, // uk
        "Kuruldu"sv, // tr
        "مثبّت"sv, // ar
        "Εγκαταστάθηκε"sv, // el
        "已安装"sv, // zh
        "نصب شد"sv, // fa
        "Инсталирано"sv, // sr
        "Nainstalováno"sv, // cs
        "Instalat"sv, // ro
        "Telepítve"sv, // hu
    },
    {
        "Installing"sv, // en
        "Instalando"sv, // es
        "Installation"sv, // fr
        "Установка"sv, // ru
        "Installation"sv, // de
        "A instalar"sv, // pt
        "Installazione"sv, // it
        "Installeren"sv, // nl
        "Installerer"sv, // nb
        "Installerar"sv, // sv
        "Asennetaan"sv, // fi
        "インストール中"sv, // ja
        "설치 중"sv, // ko
        "Instalowanie"sv, // pl
        "Встановлення"sv, // uk
        "Kuruluyor"sv, // tr
        "جارٍ التثبيت"sv, // ar
        "Εγκατάσταση"sv, // el
        "安装中"sv, // zh
        "در حال نصب"sv, // fa
        "Инсталирање"sv, // sr
        "Instalace"sv, // cs
        "Instalare"sv, // ro
        "Telepítés"sv, // hu
    },
    {
        "Installing chart data"sv, // en
        "Instalando cartas"sv, // es
        "Installation des cartes"sv, // fr
        "Установка карт"sv, // ru
        "Kartendaten installieren"sv, // de
        "Instalação das cartas"sv, // pt
        "Installazione delle carte"sv, // it
        "Kaarten installeren"sv, // nl
        "Installerer kart"sv, // nb
        "Installerar sjökort"sv, // sv
        "Karttojen asennus"sv, // fi
        "海図のインストール"sv, // ja
        "해도 설치"sv, // ko
        "Instalowanie map"sv, // pl
        "Встановлення карт"sv, // uk
        "Haritalar yükleniyor"sv, // tr
        "تثبيت الخرائط"sv, // ar
        "Εγκατάσταση χαρτών"sv, // el
        "正在安装海图"sv, // zh
        "نصب نقشه‌ها"sv, // fa
        "Инсталација карата"sv, // sr
        "Instalace map"sv, // cs
        "Instalarea hărților"sv, // ro
        "Térképek telepítése"sv, // hu
    },
    {
        "Installing charts"sv, // en
        "Instalando cartas"sv, // es
        "Installation des cartes"sv, // fr
        "Установка карт"sv, // ru
        "Karten installieren"sv, // de
        "A instalar cartas"sv, // pt
        "Installazione carte"sv, // it
        "Kaarten installeren"sv, // nl
        "Installerer kart"sv, // nb
        "Installerar kartor"sv, // sv
        "Asennetaan karttoja"sv, // fi
        "海図をインストール中"sv, // ja
        "해도 설치 중"sv, // ko
        "Instalowanie map"sv, // pl
        "Встановлення карт"sv, // uk
        "Haritalar kuruluyor"sv, // tr
        "تثبيت الخرائط"sv, // ar
        "Εγκατάσταση χαρτών"sv, // el
        "正在安装海图"sv, // zh
        "نصب نقشه‌ها"sv, // fa
        "Инсталирање карата"sv, // sr
        "Instalace map"sv, // cs
        "Instalare hărți"sv, // ro
        "Térképek telepítése"sv, // hu
    },
    {
        "Insufficient overhead clearance"sv, // en
        "Altura libre insuficiente"sv, // es
        "Tirant d’air insuffisant"sv, // fr
        "Недостаточный высотный габарит"sv, // ru
        "Zu geringe Durchfahrtshöhe"sv, // de
        "Altura livre insuficiente"sv, // pt
        "Altezza libera insufficiente"sv, // it
        "Onvoldoende doorvaarthoogte"sv, // nl
        "For lav seilingshøyde"sv, // nb
        "Otillräcklig segelfri höjd"sv, // sv
        "Alituskorkeus ei riitä"sv, // fi
        "桁下高不足"sv, // ja
        "통과 높이 부족"sv, // ko
        "Za mały prześwit"sv, // pl
        "Недостатня висота проходу"sv, // uk
        "Geçiş yüksekliği yetersiz"sv, // tr
        "الخلوص الرأسي غير كافٍ"sv, // ar
        "Ανεπαρκές ελεύθερο ύψος"sv, // el
        "净空高度不足"sv, // zh
        "ارتفاع آزاد ناکافی"sv, // fa
        "Недовољна висина пролаза"sv, // sr
        "Nedostatečná podjezdná výška"sv, // cs
        "Înălțime de trecere insuficientă"sv, // ro
        "Elégtelen szabad magasság"sv, // hu
    },
    {
        "Insufficient space"sv, // en
        "Espacio insuficiente"sv, // es
        "Espace insuffisant"sv, // fr
        "Мало места"sv, // ru
        "Nicht genug Platz"sv, // de
        "Espaço insuficiente"sv, // pt
        "Spazio insufficiente"sv, // it
        "Te weinig ruimte"sv, // nl
        "For lite plass"sv, // nb
        "För lite utrymme"sv, // sv
        "Tila ei riitä"sv, // fi
        "空き容量不足"sv, // ja
        "공간 부족"sv, // ko
        "Za mało miejsca"sv, // pl
        "Бракує місця"sv, // uk
        "Yetersiz alan"sv, // tr
        "المساحة غير كافية"sv, // ar
        "Ανεπαρκής χώρος"sv, // el
        "空间不足"sv, // zh
        "فضای ناکافی"sv, // fa
        "Недовољно места"sv, // sr
        "Nedostatek místa"sv, // cs
        "Spațiu insuficient"sv, // ro
        "Nincs elég hely"sv, // hu
    },
    {
        "Invalid GPX"sv, // en
        "GPX no válido"sv, // es
        "GPX invalide"sv, // fr
        "Ошибка GPX"sv, // ru
        "Ungültiges GPX"sv, // de
        "GPX inválido"sv, // pt
        "GPX errato"sv, // it
        "Ongeldige GPX"sv, // nl
        "Ugyldig GPX"sv, // nb
        "Ogiltig GPX"sv, // sv
        "Virheellinen GPX"sv, // fi
        "GPXエラー"sv, // ja
        "잘못된 GPX"sv, // ko
        "Błąd GPX"sv, // pl
        "Помилка GPX"sv, // uk
        "Geçersiz GPX"sv, // tr
        "خطأ GPX"sv, // ar
        "Σφάλμα GPX"sv, // el
        "GPX 错误"sv, // zh
        "خطای GPX"sv, // fa
        "Грешка GPX"sv, // sr
        "Chyba GPX"sv, // cs
        "Eroare GPX"sv, // ro
        "GPX hiba"sv, // hu
    },
    {
        "Invalid value"sv, // en
        "Valor no válido"sv, // es
        "Valeur incorrecte"sv, // fr
        "Неверное значение"sv, // ru
        "Ungültiger Wert"sv, // de
        "Valor inválido"sv, // pt
        "Valore errato"sv, // it
        "Ongeldige waarde"sv, // nl
        "Ugyldig verdi"sv, // nb
        "Ogiltigt värde"sv, // sv
        "Virheellinen arvo"sv, // fi
        "値が無効"sv, // ja
        "잘못된 값"sv, // ko
        "Błędna wartość"sv, // pl
        "Хибне значення"sv, // uk
        "Geçersiz değer"sv, // tr
        "قيمة غير صالحة"sv, // ar
        "Άκυρη τιμή"sv, // el
        "无效值"sv, // zh
        "مقدار نامعتبر"sv, // fa
        "Неисправна вредност"sv, // sr
        "Neplatná hodnota"sv, // cs
        "Valoare invalidă"sv, // ro
        "Érvénytelen érték"sv, // hu
    },
    {
        "Japan"sv, // en
        "Japón"sv, // es
        "Japon"sv, // fr
        "Япония"sv, // ru
        "Japan"sv, // de
        "Japão"sv, // pt
        "Giappone"sv, // it
        "Japan"sv, // nl
        "Japan"sv, // nb
        "Japan"sv, // sv
        "Japani"sv, // fi
        "日本"sv, // ja
        "일본"sv, // ko
        "Japonia"sv, // pl
        "Японія"sv, // uk
        "Japonya"sv, // tr
        "اليابان"sv, // ar
        "Ιαπωνία"sv, // el
        "日本"sv, // zh
        "ژاپن"sv, // fa
        "Јапан"sv, // sr
        "Japonsko"sv, // cs
        "Japonia"sv, // ro
        "Japán"sv, // hu
    },
    {
        "Japan and surrounding waters"sv, // en
        "Japón y aguas próximas"sv, // es
        "Japon et eaux voisines"sv, // fr
        "Япония и прилегающие воды"sv, // ru
        "Japan und umliegende Gewässer"sv, // de
        "Japão e águas próximas"sv, // pt
        "Giappone e acque circostanti"sv, // it
        "Japan en omliggende wateren"sv, // nl
        "Japan og farvannene rundt"sv, // nb
        "Japan med omgivande vatten"sv, // sv
        "Japani ja lähivedet"sv, // fi
        "日本周辺海域"sv, // ja
        "일본 및 주변 해역"sv, // ko
        "Japonia i przyległe wody"sv, // pl
        "Японія та прилеглі води"sv, // uk
        "Japonya ve çevre suları"sv, // tr
        "اليابان والمياه المحيطة"sv, // ar
        "Ιαπωνία και γύρω ύδατα"sv, // el
        "日本及周边海域"sv, // zh
        "ژاپن و آب‌های اطراف"sv, // fa
        "Јапан и околне воде"sv, // sr
        "Japonsko a okolní vody"sv, // cs
        "Japonia și apele din jur"sv, // ro
        "Japán és környező vizei"sv, // hu
    },
    {
        "Join"sv, // en
        "Unir"sv, // es
        "Joindre"sv, // fr
        "Соединить"sv, // ru
        "Verbinden"sv, // de
        "Juntar"sv, // pt
        "Unisci"sv, // it
        "Koppel"sv, // nl
        "Slå sammen"sv, // nb
        "Sammanfoga"sv, // sv
        "Yhdistä"sv, // fi
        "結合"sv, // ja
        "결합"sv, // ko
        "Połącz"sv, // pl
        "З’єднати"sv, // uk
        "Birleştir"sv, // tr
        "دمج"sv, // ar
        "Ένωση"sv, // el
        "合并"sv, // zh
        "اتصال"sv, // fa
        "Споји"sv, // sr
        "Spojit"sv, // cs
        "Unește"sv, // ro
        "Egyesítés"sv, // hu
    },
    {
        "Keep installing"sv, // en
        "Continuar la instalación"sv, // es
        "Continuer l’installation"sv, // fr
        "Продолжить установку"sv, // ru
        "Weiter installieren"sv, // de
        "Continuar a instalar"sv, // pt
        "Continua a installare"sv, // it
        "Doorgaan met installeren"sv, // nl
        "Fortsett installasjonen"sv, // nb
        "Fortsätt installera"sv, // sv
        "Jatka asennusta"sv, // fi
        "インストールを続行"sv, // ja
        "설치 계속"sv, // ko
        "Kontynuuj instalację"sv, // pl
        "Продовжити встановлення"sv, // uk
        "Kuruluma devam et"sv, // tr
        "متابعة التثبيت"sv, // ar
        "Συνέχεια εγκατάστασης"sv, // el
        "继续安装"sv, // zh
        "ادامه نصب"sv, // fa
        "Настави инсталацију"sv, // sr
        "Pokračovat v instalaci"sv, // cs
        "Continuă instalarea"sv, // ro
        "Telepítés folytatása"sv, // hu
    },
    {
        "Land exaggeration"sv, // en
        "Exageración terrestre"sv, // es
        "Exagération terrestre"sv, // fr
        "Усиление высот"sv, // ru
        "Landüberhöhung"sv, // de
        "Exagero terrestre"sv, // pt
        "Esagerazione terrestre"sv, // it
        "Landvergroting"sv, // nl
        "Høydeforsterkning"sv, // nb
        "Höjdförstärkning"sv, // sv
        "Korkeuskerroin"sv, // fi
        "陸地強調"sv, // ja
        "육지 과장"sv, // ko
        "Skala wysokości"sv, // pl
        "Посилення висот"sv, // uk
        "Kara abartısı"sv, // tr
        "تضخيم الارتفاع"sv, // ar
        "Ενίσχυση ύψους"sv, // el
        "陆地夸张系数"sv, // zh
        "بزرگنمایی ارتفاع"sv, // fa
        "Појачање висине"sv, // sr
        "Zvýraznění výšky"sv, // cs
        "Exagerare uscat"sv, // ro
        "Magassági szorzó"sv, // hu
    },
    {
        "Land relief"sv, // en
        "Relieve terrestre"sv, // es
        "Relief terrestre"sv, // fr
        "Рельеф суши"sv, // ru
        "Landrelief"sv, // de
        "Relevo terrestre"sv, // pt
        "Rilievo terrestre"sv, // it
        "Landreliëf"sv, // nl
        "Landrelieff"sv, // nb
        "Landrelief"sv, // sv
        "Maanpinta"sv, // fi
        "陸地地形"sv, // ja
        "육지 지형"sv, // ko
        "Rzeźba lądu"sv, // pl
        "Рельєф суші"sv, // uk
        "Kara yüzeyi"sv, // tr
        "تضاريس اليابسة"sv, // ar
        "Ανάγλυφο ξηράς"sv, // el
        "陆地地形"sv, // zh
        "ناهمواری خشکی"sv, // fa
        "Рељеф копна"sv, // sr
        "Reliéf pevniny"sv, // cs
        "Relief terestru"sv, // ro
        "Szárazföld"sv, // hu
    },
    {
        "Land, obstruction or prohibited passage"sv, // en
        "Tierra, obstáculo o paso prohibido"sv, // es
        "Terre, obstacle ou passage interdit"sv, // fr
        "Суша, препятствие или запрет прохода"sv, // ru
        "Land, Hindernis oder Durchfahrt verboten"sv, // de
        "Terra, obstáculo ou passagem proibida"sv, // pt
        "Terra, ostacolo o passaggio vietato"sv, // it
        "Land, obstakel of verboden doorvaart"sv, // nl
        "Land, hindring eller forbudt farvann"sv, // nb
        "Land, hinder eller förbjuden passage"sv, // sv
        "Maa, este tai kielletty kulku"sv, // fi
        "陸地、障害物、または通航禁止"sv, // ja
        "육지, 장애물 또는 통항 금지"sv, // ko
        "Ląd, przeszkoda lub zakaz przejścia"sv, // pl
        "Суша, перешкода або заборона проходу"sv, // uk
        "Kara, engel veya yasak geçiş"sv, // tr
        "يابسة أو عائق أو ممر محظور"sv, // ar
        "Ξηρά, εμπόδιο ή απαγορευμένη διέλευση"sv, // el
        "陆地、障碍物或禁航区"sv, // zh
        "خشکی، مانع یا عبور ممنوع"sv, // fa
        "Копно, препрека или забрањен пролаз"sv, // sr
        "Pevnina, překážka nebo zakázaný průjezd"sv, // cs
        "Uscat, obstacol sau trecere interzisă"sv, // ro
        "Szárazföld, akadály vagy tiltott áthaladás"sv, // hu
    },
    {
        "Language"sv, // en
        "Idioma"sv, // es
        "Langue"sv, // fr
        "Язык"sv, // ru
        "Sprache"sv, // de
        "Idioma"sv, // pt
        "Lingua"sv, // it
        "Taal"sv, // nl
        "Språk"sv, // nb
        "Språk"sv, // sv
        "Kieli"sv, // fi
        "言語"sv, // ja
        "언어"sv, // ko
        "Język"sv, // pl
        "Мова"sv, // uk
        "Dil"sv, // tr
        "اللغة"sv, // ar
        "Γλώσσα"sv, // el
        "语言"sv, // zh
        "زبان"sv, // fa
        "Језик"sv, // sr
        "Jazyk"sv, // cs
        "Limba"sv, // ro
        "Nyelv"sv, // hu
    },
    {
        "Last GPS position"sv, // en
        "Última posición GPS"sv, // es
        "Dernière position GPS"sv, // fr
        "Последняя позиция GPS"sv, // ru
        "Letzte GPS-Position"sv, // de
        "Última posição GPS"sv, // pt
        "Ultima posizione GPS"sv, // it
        "Laatste GPS-positie"sv, // nl
        "Siste GPS-posisjon"sv, // nb
        "Senaste GPS-position"sv, // sv
        "Viimeisin GPS-sijainti"sv, // fi
        "最後のGPS位置"sv, // ja
        "마지막 GPS 위치"sv, // ko
        "Ostatnia pozycja GPS"sv, // pl
        "Остання позиція GPS"sv, // uk
        "Son GPS konumu"sv, // tr
        "آخر موقع GPS"sv, // ar
        "Τελευταία θέση GPS"sv, // el
        "最后的 GPS 位置"sv, // zh
        "آخرین موقعیت GPS"sv, // fa
        "Последња GPS позиција"sv, // sr
        "Poslední poloha GPS"sv, // cs
        "Ultima poziție GPS"sv, // ro
        "Utolsó GPS-pozíció"sv, // hu
    },
    {
        "Later"sv, // en
        "Después"sv, // es
        "Reculer"sv, // fr
        "Позже"sv, // ru
        "Später"sv, // de
        "Depois"sv, // pt
        "Dopo"sv, // it
        "Later"sv, // nl
        "Senere"sv, // nb
        "Senare"sv, // sv
        "Myöhemmin"sv, // fi
        "後へ"sv, // ja
        "뒤로"sv, // ko
        "Później"sv, // pl
        "Пізніше"sv, // uk
        "Sonra"sv, // tr
        "بعد"sv, // ar
        "Μετά"sv, // el
        "后移"sv, // zh
        "بعد"sv, // fa
        "Касније"sv, // sr
        "Později"sv, // cs
        "După"sv, // ro
        "Hátrébb"sv, // hu
    },
    {
        "Lateral"sv, // en
        "Lateral"sv, // es
        "Latéral"sv, // fr
        "Боковой"sv, // ru
        "Seitlich"sv, // de
        "Lateral"sv, // pt
        "Laterale"sv, // it
        "Zijkant"sv, // nl
        "Side"sv, // nb
        "Sidled"sv, // sv
        "Sivu"sv, // fi
        "側方"sv, // ja
        "측면"sv, // ko
        "Boczny"sv, // pl
        "Бічний"sv, // uk
        "Yanal"sv, // tr
        "جانبي"sv, // ar
        "Πλευρικό"sv, // el
        "横向"sv, // zh
        "جانبی"sv, // fa
        "Бочни"sv, // sr
        "Boční"sv, // cs
        "Lateral"sv, // ro
        "Oldalt"sv, // hu
    },
    {
        "Latitude"sv, // en
        "Latitud"sv, // es
        "Latitude"sv, // fr
        "Широта"sv, // ru
        "Breite"sv, // de
        "Latitude"sv, // pt
        "Latitudine"sv, // it
        "Breedte"sv, // nl
        "Bredde"sv, // nb
        "Latitud"sv, // sv
        "Leveys"sv, // fi
        "緯度"sv, // ja
        "위도"sv, // ko
        "Szerokość"sv, // pl
        "Широта"sv, // uk
        "Enlem"sv, // tr
        "خط العرض"sv, // ar
        "Πλάτος"sv, // el
        "纬度"sv, // zh
        "عرض"sv, // fa
        "Ширина"sv, // sr
        "Šířka"sv, // cs
        "Latitudine"sv, // ro
        "Szélesség"sv, // hu
    },
    {
        "Layers"sv, // en
        "Capas"sv, // es
        "Calques"sv, // fr
        "Слои"sv, // ru
        "Ebenen"sv, // de
        "Camadas"sv, // pt
        "Livelli"sv, // it
        "Lagen"sv, // nl
        "Lag"sv, // nb
        "Lager"sv, // sv
        "Tasot"sv, // fi
        "レイヤー"sv, // ja
        "레이어"sv, // ko
        "Warstwy"sv, // pl
        "Шари"sv, // uk
        "Katmanlar"sv, // tr
        "الطبقات"sv, // ar
        "Επίπεδα"sv, // el
        "图层"sv, // zh
        "لایه‌ها"sv, // fa
        "Слојеви"sv, // sr
        "Vrstvy"sv, // cs
        "Straturi"sv, // ro
        "Rétegek"sv, // hu
    },
    {
        "Layers hidden"sv, // en
        "Capas ocultas"sv, // es
        "Calques masqués"sv, // fr
        "Слои скрыты"sv, // ru
        "Ebenen verborgen"sv, // de
        "Camadas ocultas"sv, // pt
        "Livelli nascosti"sv, // it
        "Lagen verborgen"sv, // nl
        "Skjulte lag"sv, // nb
        "Dolda lager"sv, // sv
        "Tasoja piilossa"sv, // fi
        "非表示のレイヤーあり"sv, // ja
        "숨긴 레이어 있음"sv, // ko
        "Ukryte warstwy"sv, // pl
        "Приховані шари"sv, // uk
        "Gizli katmanlar"sv, // tr
        "طبقات مخفية"sv, // ar
        "Κρυφά επίπεδα"sv, // el
        "有隐藏图层"sv, // zh
        "لایه‌های پنهان"sv, // fa
        "Скривени слојеви"sv, // sr
        "Skryté vrstvy"sv, // cs
        "Straturi ascunse"sv, // ro
        "Rejtett rétegek"sv, // hu
    },
    {
        "Least delay"sv, // en
        "Menos espera"sv, // es
        "Attente minimale"sv, // fr
        "Меньше ждать"sv, // ru
        "Kurze Wartezeit"sv, // de
        "Menos espera"sv, // pt
        "Meno attesa"sv, // it
        "Minste wachttijd"sv, // nl
        "Kort ventetid"sv, // nb
        "Minst väntan"sv, // sv
        "Lyhin odotus"sv, // fi
        "待ち時間最短"sv, // ja
        "최소 대기"sv, // ko
        "Bez opóźnień"sv, // pl
        "Менше чекати"sv, // uk
        "Az bekleme"sv, // tr
        "أقل تأخير"sv, // ar
        "Ελάχιστη αναμονή"sv, // el
        "最少等待"sv, // zh
        "کمترین تأخیر"sv, // fa
        "Мање чекања"sv, // sr
        "Krátké čekání"sv, // cs
        "Minimă așteptare"sv, // ro
        "Kevés várakozás"sv, // hu
    },
    {
        "Leave unknown values blank."sv, // en
        "Deja en blanco lo que no sepas."sv, // es
        "Laissez vides les champs inconnus."sv, // fr
        "Оставьте неизвестные поля пустыми."sv, // ru
        "Unbekannte Werte frei lassen."sv, // de
        "Deixe em branco o que não souber."sv, // pt
        "Lascia vuoti i dati sconosciuti."sv, // it
        "Laat onbekende waarden leeg."sv, // nl
        "La ukjente felt stå tomme."sv, // nb
        "Lämna okända värden tomma."sv, // sv
        "Jätä tuntemattomat arvot tyhjiksi."sv, // fi
        "不明な項目は空欄にしてください。"sv, // ja
        "모르는 값은 비워 두세요."sv, // ko
        "Nieznane pola zostaw puste."sv, // pl
        "Залиште невідомі поля порожніми."sv, // uk
        "Bilmediğiniz alanları boş bırakın."sv, // tr
        "اترك القيم المجهولة فارغة."sv, // ar
        "Αφήστε κενές τις άγνωστες τιμές."sv, // el
        "不确定的数值请留空。"sv, // zh
        "مقادیر نامعلوم را خالی بگذارید."sv, // fa
        "Непозната поља оставите празна."sv, // sr
        "Neznámé údaje nechte prázdné."sv, // cs
        "Lăsați libere câmpurile necunoscute."sv, // ro
        "Az ismeretlen értékeket hagyja üresen."sv, // hu
    },
    {
        "Length"sv, // en
        "Eslora"sv, // es
        "Longueur"sv, // fr
        "Длина"sv, // ru
        "Länge"sv, // de
        "Comprimento"sv, // pt
        "Lunghezza"sv, // it
        "Lengte"sv, // nl
        "Lengde"sv, // nb
        "Längd"sv, // sv
        "Pituus"sv, // fi
        "全長"sv, // ja
        "길이"sv, // ko
        "Długość"sv, // pl
        "Довжина"sv, // uk
        "Boy"sv, // tr
        "الطول"sv, // ar
        "Μήκος"sv, // el
        "船长"sv, // zh
        "طول"sv, // fa
        "Дужина"sv, // sr
        "Délka"sv, // cs
        "Lungime"sv, // ro
        "Hossz"sv, // hu
    },
    {
        "Light azimuth"sv, // en
        "Acimut de luz"sv, // es
        "Azimut lumineux"sv, // fr
        "Азимут света"sv, // ru
        "Lichtazimut"sv, // de
        "Azimute da luz"sv, // pt
        "Azimut luce"sv, // it
        "Lichtazimut"sv, // nl
        "Lysretning"sv, // nb
        "Ljusriktning"sv, // sv
        "Valon suunta"sv, // fi
        "光源方位"sv, // ja
        "광원 방위각"sv, // ko
        "Azymut światła"sv, // pl
        "Азимут світла"sv, // uk
        "Işık azimutu"sv, // tr
        "سمت الضوء"sv, // ar
        "Αζιμούθιο φωτός"sv, // el
        "光源方位角"sv, // zh
        "سمت نور"sv, // fa
        "Азимут светла"sv, // sr
        "Azimut světla"sv, // cs
        "Azimut lumină"sv, // ro
        "Fény iránya"sv, // hu
    },
    {
        "Light elevation"sv, // en
        "Elevación de luz"sv, // es
        "Hauteur de lumière"sv, // fr
        "Угол света"sv, // ru
        "Lichthöhe"sv, // de
        "Elevação da luz"sv, // pt
        "Elevazione luce"sv, // it
        "Lichthoogte"sv, // nl
        "Lyshøyde"sv, // nb
        "Ljushöjd"sv, // sv
        "Valon korkeus"sv, // fi
        "光源高度"sv, // ja
        "광원 고도"sv, // ko
        "Wysokość światła"sv, // pl
        "Висота світла"sv, // uk
        "Işık yüksekliği"sv, // tr
        "ارتفاع الضوء"sv, // ar
        "Ύψος φωτός"sv, // el
        "光源高度角"sv, // zh
        "ارتفاع نور"sv, // fa
        "Висина светла"sv, // sr
        "Výška světla"sv, // cs
        "Elevație lumină"sv, // ro
        "Fény magassága"sv, // hu
    },
    {
        "Loading"sv, // en
        "Cargando"sv, // es
        "Chargement"sv, // fr
        "Загрузка"sv, // ru
        "Laden"sv, // de
        "Carregando"sv, // pt
        "Caricamento"sv, // it
        "Laden"sv, // nl
        "Laster"sv, // nb
        "Läser in"sv, // sv
        "Ladataan"sv, // fi
        "読込中"sv, // ja
        "로딩 중"sv, // ko
        "Ładowanie"sv, // pl
        "Завантаження"sv, // uk
        "Yükleniyor"sv, // tr
        "تحميل"sv, // ar
        "Φόρτωση"sv, // el
        "加载中"sv, // zh
        "بارگذاری"sv, // fa
        "Учитавање"sv, // sr
        "Načítání"sv, // cs
        "Încărcare"sv, // ro
        "Betöltés"sv, // hu
    },
    {
        "Loading NOAA portrayal"sv, // en
        "Cargando vista NOAA"sv, // es
        "Chargement du rendu NOAA"sv, // fr
        "Загрузка изображения NOAA"sv, // ru
        "NOAA-Darstellung laden"sv, // de
        "Carregando vista NOAA"sv, // pt
        "Caricamento vista NOAA"sv, // it
        "NOAA-weergave laden"sv, // nl
        "Laster NOAA-visning"sv, // nb
        "Läser in NOAA-vy"sv, // sv
        "Ladataan NOAA-näkymää"sv, // fi
        "NOAA表示読込中"sv, // ja
        "NOAA 표시 로드 중"sv, // ko
        "Ładowanie widoku NOAA"sv, // pl
        "Завантаження вигляду NOAA"sv, // uk
        "NOAA görünümü yükleniyor"sv, // tr
        "تحميل عرض NOAA"sv, // ar
        "Φόρτωση προβολής NOAA"sv, // el
        "正在加载 NOAA 图像"sv, // zh
        "بارگذاری نمای NOAA"sv, // fa
        "Учитавање приказа NOAA"sv, // sr
        "Načítání zobrazení NOAA"sv, // cs
        "Încărcare vedere NOAA"sv, // ro
        "NOAA nézet betöltése"sv, // hu
    },
    {
        "Loading charts"sv, // en
        "Cargando cartas"sv, // es
        "Chargement des cartes"sv, // fr
        "Загрузка карт"sv, // ru
        "Karten laden"sv, // de
        "Carregando cartas"sv, // pt
        "Caricamento carte"sv, // it
        "Kaarten laden"sv, // nl
        "Laster kart"sv, // nb
        "Läser in sjökort"sv, // sv
        "Ladataan karttoja"sv, // fi
        "海図読込中"sv, // ja
        "해도 로딩 중"sv, // ko
        "Ładowanie map"sv, // pl
        "Завантаження карт"sv, // uk
        "Haritalar yükleniyor"sv, // tr
        "تحميل الخرائط"sv, // ar
        "Φόρτωση χαρτών"sv, // el
        "正在加载海图"sv, // zh
        "بارگذاری نقشه‌ها"sv, // fa
        "Учитавање карата"sv, // sr
        "Načítání map"sv, // cs
        "Încărcare hărți"sv, // ro
        "Térképek betöltése"sv, // hu
    },
    {
        "Loading relief detail"sv, // en
        "Cargando relieve"sv, // es
        "Chargement du relief"sv, // fr
        "Загрузка рельефа"sv, // ru
        "Relief laden"sv, // de
        "Carregando relevo"sv, // pt
        "Caricamento rilievo"sv, // it
        "Reliëf laden"sv, // nl
        "Laster relieff"sv, // nb
        "Läser in relief"sv, // sv
        "Ladataan maastoa"sv, // fi
        "地形読込中"sv, // ja
        "지형 로드 중"sv, // ko
        "Ładowanie rzeźby"sv, // pl
        "Завантаження рельєфу"sv, // uk
        "Arazi yükleniyor"sv, // tr
        "تحميل التضاريس"sv, // ar
        "Φόρτωση ανάγλυφου"sv, // el
        "正在加载地形"sv, // zh
        "بارگذاری ناهمواری"sv, // fa
        "Учитавање рељефа"sv, // sr
        "Načítání reliéfu"sv, // cs
        "Încărcare relief"sv, // ro
        "Domborzat betöltése"sv, // hu
    },
    {
        "Local ENC files"sv, // en
        "Archivos ENC locales"sv, // es
        "Fichiers ENC locaux"sv, // fr
        "Локальные ENC"sv, // ru
        "Lokale ENC-Dateien"sv, // de
        "Arquivos ENC locais"sv, // pt
        "File ENC locali"sv, // it
        "Lokale ENC-bestanden"sv, // nl
        "Lokale ENC-filer"sv, // nb
        "Lokala ENC-filer"sv, // sv
        "Paikalliset ENC-tiedostot"sv, // fi
        "ローカルENC"sv, // ja
        "로컬 ENC 파일"sv, // ko
        "Lokalne pliki ENC"sv, // pl
        "Локальні ENC"sv, // uk
        "Yerel ENC dosyaları"sv, // tr
        "ملفات ENC محلية"sv, // ar
        "Τοπικά αρχεία ENC"sv, // el
        "本地 ENC 文件"sv, // zh
        "پرونده‌های محلی ENC"sv, // fa
        "Локални ENC"sv, // sr
        "Místní soubory ENC"sv, // cs
        "Fișiere ENC locale"sv, // ro
        "Helyi ENC fájlok"sv, // hu
    },
    {
        "Longitude"sv, // en
        "Longitud"sv, // es
        "Longitude"sv, // fr
        "Долгота"sv, // ru
        "Länge"sv, // de
        "Longitude"sv, // pt
        "Longitudine"sv, // it
        "Lengte"sv, // nl
        "Lengde"sv, // nb
        "Longitud"sv, // sv
        "Pituus"sv, // fi
        "経度"sv, // ja
        "경도"sv, // ko
        "Długość"sv, // pl
        "Довгота"sv, // uk
        "Boylam"sv, // tr
        "خط الطول"sv, // ar
        "Μήκος"sv, // el
        "经度"sv, // zh
        "طول"sv, // fa
        "Дужина"sv, // sr
        "Délka"sv, // cs
        "Longitudine"sv, // ro
        "Hosszúság"sv, // hu
    },
    {
        "Look ahead"sv, // en
        "Anticipar"sv, // es
        "Anticipation"sv, // fr
        "Упреждение"sv, // ru
        "Vorausschau"sv, // de
        "Antecipar"sv, // pt
        "Anticipo"sv, // it
        "Vooruitkijken"sv, // nl
        "Se frem"sv, // nb
        "Se framåt"sv, // sv
        "Ennakointi"sv, // fi
        "前方を表示"sv, // ja
        "앞 보기"sv, // ko
        "Wyprzedzenie"sv, // pl
        "Випередження"sv, // uk
        "İleri bakış"sv, // tr
        "استباق"sv, // ar
        "Προβολή εμπρός"sv, // el
        "前瞻"sv, // zh
        "نگاه به جلو"sv, // fa
        "Поглед унапред"sv, // sr
        "Výhled vpřed"sv, // cs
        "Avans"sv, // ro
        "Előretekintés"sv, // hu
    },
    {
        "Low"sv, // en
        "Bajamar"sv, // es
        "Basse mer"sv, // fr
        "Малая вода"sv, // ru
        "Niedrigwasser"sv, // de
        "Baixa-mar"sv, // pt
        "Bassa"sv, // it
        "Laag"sv, // nl
        "Fjære"sv, // nb
        "Lågvatten"sv, // sv
        "Alavesi"sv, // fi
        "干潮"sv, // ja
        "간조"sv, // ko
        "Odpływ"sv, // pl
        "Мала вода"sv, // uk
        "Alçak"sv, // tr
        "الجزر"sv, // ar
        "Ρηχία"sv, // el
        "低潮"sv, // zh
        "جزر"sv, // fa
        "Осека"sv, // sr
        "Odliv"sv, // cs
        "Reflux"sv, // ro
        "Apály"sv, // hu
    },
    {
        "Lower depth bound below requirement"sv, // en
        "Profundidad mínima insuficiente"sv, // es
        "Profondeur minimale insuffisante"sv, // fr
        "Недостаточная минимальная глубина"sv, // ru
        "Mindesttiefe unterschritten"sv, // de
        "Profundidade mínima insuficiente"sv, // pt
        "Profondità minima insufficiente"sv, // it
        "Onvoldoende minimumdiepte"sv, // nl
        "Utilstrekkelig minstedybde"sv, // nb
        "Minimidjupet räcker inte"sv, // sv
        "Vähimmäissyvyys ei riitä"sv, // fi
        "最低水深不足"sv, // ja
        "최소 수심 부족"sv, // ko
        "Za mała głębokość minimalna"sv, // pl
        "Недостатня мінімальна глибина"sv, // uk
        "Asgari derinlik yetersiz"sv, // tr
        "الحد الأدنى للعمق غير كافٍ"sv, // ar
        "Ανεπαρκές ελάχιστο βάθος"sv, // el
        "最小水深不足"sv, // zh
        "حداقل عمق ناکافی"sv, // fa
        "Недовољна минимална дубина"sv, // sr
        "Nedostatečná minimální hloubka"sv, // cs
        "Adâncime minimă insuficientă"sv, // ro
        "Elégtelen minimális mélység"sv, // hu
    },
    {
        "METERS"sv, // en
        "METROS"sv, // es
        "MÈTRES"sv, // fr
        "МЕТРЫ"sv, // ru
        "METER"sv, // de
        "METROS"sv, // pt
        "METRI"sv, // it
        "METER"sv, // nl
        "METER"sv, // nb
        "METER"sv, // sv
        "METRIT"sv, // fi
        "メートル"sv, // ja
        "미터"sv, // ko
        "METRY"sv, // pl
        "МЕТРИ"sv, // uk
        "METRE"sv, // tr
        "أمتار"sv, // ar
        "ΜΕΤΡΑ"sv, // el
        "米"sv, // zh
        "متر"sv, // fa
        "МЕТРИ"sv, // sr
        "METRY"sv, // cs
        "METRI"sv, // ro
        "MÉTER"sv, // hu
    },
    {
        "MIXED UNITS"sv, // en
        "UNID. MIXTAS"sv, // es
        "UNITÉS MIXTES"sv, // fr
        "РАЗНЫЕ ЕД."sv, // ru
        "GEMISCHT"sv, // de
        "UNID. MISTAS"sv, // pt
        "UNITÀ MISTE"sv, // it
        "GEMENGD"sv, // nl
        "BLANDET"sv, // nb
        "BLANDAT"sv, // sv
        "ERI YKSIKÖT"sv, // fi
        "単位混在"sv, // ja
        "단위 혼합"sv, // ko
        "RÓŻNE JEDN."sv, // pl
        "РІЗНІ ОД."sv, // uk
        "KARIŞIK"sv, // tr
        "وحدات مختلطة"sv, // ar
        "ΜΙΚΤΕΣ ΜΟΝ."sv, // el
        "混合单位"sv, // zh
        "واحدهای مختلف"sv, // fa
        "РАЗНЕ ЈЕД."sv, // sr
        "RŮZNÉ JEDN."sv, // cs
        "UNITĂȚI MIXTE"sv, // ro
        "VEGYES"sv, // hu
    },
    {
        "Magnification"sv, // en
        "Ampliación"sv, // es
        "Agrandissement"sv, // fr
        "Увеличение"sv, // ru
        "Vergrößerung"sv, // de
        "Ampliação"sv, // pt
        "Ingrandimento"sv, // it
        "Vergroting"sv, // nl
        "Forstørrelse"sv, // nb
        "Förstoring"sv, // sv
        "Suurennus"sv, // fi
        "拡大率"sv, // ja
        "확대"sv, // ko
        "Powiększenie"sv, // pl
        "Збільшення"sv, // uk
        "Büyütme"sv, // tr
        "التكبير"sv, // ar
        "Μεγέθυνση"sv, // el
        "放大"sv, // zh
        "بزرگ‌نمایی"sv, // fa
        "Увећање"sv, // sr
        "Zvětšení"sv, // cs
        "Mărire"sv, // ro
        "Nagyítás"sv, // hu
    },
    {
        "Make route"sv, // en
        "Crear ruta"sv, // es
        "Créer route"sv, // fr
        "В маршрут"sv, // ru
        "Route anlegen"sv, // de
        "Criar rota"sv, // pt
        "Crea rotta"sv, // it
        "Maak route"sv, // nl
        "Lag rute"sv, // nb
        "Skapa rutt"sv, // sv
        "Luo reitti"sv, // fi
        "航路作成"sv, // ja
        "항로 만들기"sv, // ko
        "Utwórz trasę"sv, // pl
        "Створити маршрут"sv, // uk
        "Rota oluştur"sv, // tr
        "إنشاء مسار"sv, // ar
        "Νέα πορεία"sv, // el
        "创建航线"sv, // zh
        "ایجاد مسیر"sv, // fa
        "Направи руту"sv, // sr
        "Vytvořit trasu"sv, // cs
        "Creează ruta"sv, // ro
        "Új útvonal"sv, // hu
    },
    {
        "Man overboard"sv, // en
        "Hombre al agua"sv, // es
        "Homme à la mer"sv, // fr
        "Человек за бортом"sv, // ru
        "Mann über Bord"sv, // de
        "Homem ao mar"sv, // pt
        "Uomo in mare"sv, // it
        "Man overboord"sv, // nl
        "Mann over bord"sv, // nb
        "Man överbord"sv, // sv
        "Mies yli laidan"sv, // fi
        "落水者"sv, // ja
        "익수자"sv, // ko
        "Człowiek za burtą"sv, // pl
        "Людина за бортом"sv, // uk
        "Denize adam düştü"sv, // tr
        "رجل في البحر"sv, // ar
        "Άνθρωπος στη θάλασσα"sv, // el
        "人员落水"sv, // zh
        "سقوط به دریا"sv, // fa
        "Човек у мору"sv, // sr
        "Muž přes palubu"sv, // cs
        "Om la apă"sv, // ro
        "Ember a vízben"sv, // hu
    },
    {
        "Maritime fathoms"sv, // en
        "Brazas"sv, // es
        "Brasses"sv, // fr
        "Морские сажени"sv, // ru
        "Nautisch in Faden"sv, // de
        "Braças"sv, // pt
        "Braccia"sv, // it
        "Vadems"sv, // nl
        "Favner"sv, // nb
        "Famnar"sv, // sv
        "Sylejä"sv, // fi
        "ファゾム"sv, // ja
        "패덤"sv, // ko
        "Sążnie"sv, // pl
        "Морські сажні"sv, // uk
        "Kulaç"sv, // tr
        "قامات بحرية"sv, // ar
        "Οργιές"sv, // el
        "英寻"sv, // zh
        "فاتوم"sv, // fa
        "Хвати"sv, // sr
        "Sáhy"sv, // cs
        "Brațe"sv, // ro
        "Öl"sv, // hu
    },
    {
        "Maritime imperial"sv, // en
        "Imperial náutico"sv, // es
        "Impérial marin"sv, // fr
        "Морские британские"sv, // ru
        "Nautisch imperial"sv, // de
        "Imperial náutico"sv, // pt
        "Imperiale nautico"sv, // it
        "Nautisch Engels"sv, // nl
        "Nautisk britisk"sv, // nb
        "Nautiskt brittiskt"sv, // sv
        "Merikulku, jalat"sv, // fi
        "海用ヤード・ポンド法"sv, // ja
        "해상 야드파운드법"sv, // ko
        "Morskie brytyjskie"sv, // pl
        "Морські британські"sv, // uk
        "Denizcilik İngiliz"sv, // tr
        "بحري بريطاني"sv, // ar
        "Ναυτικές αγγλικές"sv, // el
        "航海英制"sv, // zh
        "دریایی انگلیسی"sv, // fa
        "Наутичке британске"sv, // sr
        "Námořní britské"sv, // cs
        "Nautice imperiale"sv, // ro
        "Hajózási angolszász"sv, // hu
    },
    {
        "Maritime metric"sv, // en
        "Métrico náutico"sv, // es
        "Métrique marin"sv, // fr
        "Морские метрические"sv, // ru
        "Nautisch metrisch"sv, // de
        "Métrico náutico"sv, // pt
        "Metrico nautico"sv, // it
        "Nautisch metrisch"sv, // nl
        "Nautisk metrisk"sv, // nb
        "Nautiskt metriskt"sv, // sv
        "Merikulku, metrit"sv, // fi
        "海用メートル法"sv, // ja
        "해상 미터법"sv, // ko
        "Morskie metryczne"sv, // pl
        "Морські метричні"sv, // uk
        "Denizcilik metrik"sv, // tr
        "بحري متري"sv, // ar
        "Ναυτικές μετρικές"sv, // el
        "航海公制"sv, // zh
        "دریایی متریک"sv, // fa
        "Наутичке метричке"sv, // sr
        "Námořní metrické"sv, // cs
        "Nautice metrice"sv, // ro
        "Hajózási metrikus"sv, // hu
    },
    {
        "Marks"sv, // en
        "Marcas"sv, // es
        "Marques"sv, // fr
        "Метки"sv, // ru
        "Marken"sv, // de
        "Marcas"sv, // pt
        "Segni"sv, // it
        "Markeringen"sv, // nl
        "Merker"sv, // nb
        "Märken"sv, // sv
        "Merkit"sv, // fi
        "マーク"sv, // ja
        "표지"sv, // ko
        "Znaki"sv, // pl
        "Мітки"sv, // uk
        "İşaretler"sv, // tr
        "علامات"sv, // ar
        "Σημάδια"sv, // el
        "标记"sv, // zh
        "نشانه‌ها"sv, // fa
        "Ознаке"sv, // sr
        "Značky"sv, // cs
        "Marcaje"sv, // ro
        "Jelek"sv, // hu
    },
    {
        "Maximum 2048 points"sv, // en
        "Máximo 2048 puntos"sv, // es
        "2048 points maximum"sv, // fr
        "Не более 2048 точек"sv, // ru
        "Höchstens 2048 Punkte"sv, // de
        "Máximo de 2048 pontos"sv, // pt
        "Massimo 2048 punti"sv, // it
        "Maximaal 2048 punten"sv, // nl
        "Maks 2048 punkter"sv, // nb
        "Högst 2048 punkter"sv, // sv
        "Enintään 2048 pistettä"sv, // fi
        "最大2048地点"sv, // ja
        "최대 2048개 지점"sv, // ko
        "Maksymalnie 2048 punktów"sv, // pl
        "Не більше 2048 точок"sv, // uk
        "En fazla 2048 nokta"sv, // tr
        "2048 نقطة كحد أقصى"sv, // ar
        "Έως 2048 σημεία"sv, // el
        "最多2048个点"sv, // zh
        "حداکثر 2048 نقطه"sv, // fa
        "Највише 2048 тачака"sv, // sr
        "Nejvýše 2048 bodů"sv, // cs
        "Maximum 2048 de puncte"sv, // ro
        "Legfeljebb 2048 pont"sv, // hu
    },
    {
        "Maximum 32 via points"sv, // en
        "Máximo 32 puntos intermedios"sv, // es
        "32 points de passage maximum"sv, // fr
        "Не более 32 промежуточных точек"sv, // ru
        "Höchstens 32 Zwischenziele"sv, // de
        "Máximo de 32 pontos intermédios"sv, // pt
        "Massimo 32 punti intermedi"sv, // it
        "Maximaal 32 tussenpunten"sv, // nl
        "Maks 32 mellompunkter"sv, // nb
        "Högst 32 delmål"sv, // sv
        "Enintään 32 välipistettä"sv, // fi
        "経由地は最大32地点"sv, // ja
        "경유지 최대 32개"sv, // ko
        "Maksymalnie 32 punkty pośrednie"sv, // pl
        "Не більше 32 проміжних точок"sv, // uk
        "En fazla 32 ara nokta"sv, // tr
        "32 نقطة عبور كحد أقصى"sv, // ar
        "Έως 32 ενδιάμεσα σημεία"sv, // el
        "最多32个途经点"sv, // zh
        "حداکثر 32 نقطه میانی"sv, // fa
        "Највише 32 међутачке"sv, // sr
        "Nejvýše 32 průjezdních bodů"sv, // cs
        "Maximum 32 de puncte intermediare"sv, // ro
        "Legfeljebb 32 köztes pont"sv, // hu
    },
    {
        "Measure distance"sv, // en
        "Medir distancia"sv, // es
        "Mesurer la distance"sv, // fr
        "Измерить расстояние"sv, // ru
        "Distanz messen"sv, // de
        "Medir distância"sv, // pt
        "Misura distanza"sv, // it
        "Afstand meten"sv, // nl
        "Mål avstand"sv, // nb
        "Mät avstånd"sv, // sv
        "Mittaa etäisyys"sv, // fi
        "距離を測る"sv, // ja
        "거리 측정"sv, // ko
        "Zmierz odległość"sv, // pl
        "Виміряти відстань"sv, // uk
        "Mesafe ölç"sv, // tr
        "قياس المسافة"sv, // ar
        "Μέτρηση απόστασης"sv, // el
        "测量距离"sv, // zh
        "اندازه‌گیری فاصله"sv, // fa
        "Измери растојање"sv, // sr
        "Měřit vzdálenost"sv, // cs
        "Măsoară distanța"sv, // ro
        "Távolság mérése"sv, // hu
    },
    {
        "Memory limit"sv, // en
        "Límite de memoria"sv, // es
        "Limite mémoire"sv, // fr
        "Лимит памяти"sv, // ru
        "Speichergrenze"sv, // de
        "Limite de memória"sv, // pt
        "Limite memoria"sv, // it
        "Geheugenlimiet"sv, // nl
        "Minnegrense"sv, // nb
        "Minnesgräns"sv, // sv
        "Muistiraja"sv, // fi
        "メモリ制限"sv, // ja
        "메모리 한도"sv, // ko
        "Limit pamięci"sv, // pl
        "Ліміт пам’яті"sv, // uk
        "Bellek sınırı"sv, // tr
        "حد الذاكرة"sv, // ar
        "Όριο μνήμης"sv, // el
        "内存限制"sv, // zh
        "محدودیت حافظه"sv, // fa
        "Ограничење меморије"sv, // sr
        "Limit paměti"sv, // cs
        "Limită memorie"sv, // ro
        "Memóriakorlát"sv, // hu
    },
    {
        "Menu"sv, // en
        "Menú"sv, // es
        "Menu"sv, // fr
        "Меню"sv, // ru
        "Menü"sv, // de
        "Menu"sv, // pt
        "Menu"sv, // it
        "Menu"sv, // nl
        "Meny"sv, // nb
        "Meny"sv, // sv
        "Valikko"sv, // fi
        "メニュー"sv, // ja
        "메뉴"sv, // ko
        "Menu"sv, // pl
        "Меню"sv, // uk
        "Menü"sv, // tr
        "القائمة"sv, // ar
        "Μενού"sv, // el
        "菜单"sv, // zh
        "منو"sv, // fa
        "Мени"sv, // sr
        "Nabídka"sv, // cs
        "Meniu"sv, // ro
        "Menü"sv, // hu
    },
    {
        "Midship"sv, // en
        "Centro"sv, // es
        "Milieu"sv, // fr
        "Мидель"sv, // ru
        "Mitte"sv, // de
        "Meia-nau"sv, // pt
        "Centro"sv, // it
        "Midscheeps"sv, // nl
        "Midtskips"sv, // nb
        "Midskepps"sv, // sv
        "Keskikohta"sv, // fi
        "船体中央"sv, // ja
        "선체 중앙"sv, // ko
        "Śródokręcie"sv, // pl
        "Мідель"sv, // uk
        "Orta"sv, // tr
        "الوسط"sv, // ar
        "Μέσο"sv, // el
        "船中"sv, // zh
        "میانه"sv, // fa
        "Средина"sv, // sr
        "Střed"sv, // cs
        "Centru"sv, // ro
        "Közép"sv, // hu
    },
    {
        "Missed"sv, // en
        "Punto omitido"sv, // es
        "Point manqué"sv, // fr
        "Точка пропущена"sv, // ru
        "Punkt verpasst"sv, // de
        "Ponto perdido"sv, // pt
        "Punto mancato"sv, // it
        "Punt gemist"sv, // nl
        "Punkt passert"sv, // nb
        "Missad punkt"sv, // sv
        "Piste ohitettu"sv, // fi
        "地点通過"sv, // ja
        "지점 놓침"sv, // ko
        "Minięty punkt"sv, // pl
        "Точку пропущено"sv, // uk
        "Nokta kaçtı"sv, // tr
        "نقطة فائتة"sv, // ar
        "Παράλειψη"sv, // el
        "错过航点"sv, // zh
        "نقطه رد شد"sv, // fa
        "Пропуштено"sv, // sr
        "Minutí bodu"sv, // cs
        "Punct ratat"sv, // ro
        "Kihagyott pont"sv, // hu
    },
    {
        "Mode"sv, // en
        "Modo"sv, // es
        "Mode"sv, // fr
        "Режим"sv, // ru
        "Modus"sv, // de
        "Modo"sv, // pt
        "Modo"sv, // it
        "Modus"sv, // nl
        "Modus"sv, // nb
        "Läge"sv, // sv
        "Tila"sv, // fi
        "モード"sv, // ja
        "모드"sv, // ko
        "Tryb"sv, // pl
        "Режим"sv, // uk
        "Kip"sv, // tr
        "الوضع"sv, // ar
        "Τρόπος"sv, // el
        "模式"sv, // zh
        "حالت"sv, // fa
        "Режим"sv, // sr
        "Režim"sv, // cs
        "Mod"sv, // ro
        "Mód"sv, // hu
    },
    {
        "More"sv, // en
        "Más"sv, // es
        "Suite"sv, // fr
        "Ещё"sv, // ru
        "Weiter"sv, // de
        "Mais"sv, // pt
        "Altro"sv, // it
        "Meer"sv, // nl
        "Mer"sv, // nb
        "Mer"sv, // sv
        "Lisää"sv, // fi
        "次へ"sv, // ja
        "더 보기"sv, // ko
        "Więcej"sv, // pl
        "Ще"sv, // uk
        "Devam"sv, // tr
        "المزيد"sv, // ar
        "Άλλα"sv, // el
        "更多"sv, // zh
        "بیشتر"sv, // fa
        "Још"sv, // sr
        "Další"sv, // cs
        "Mai mult"sv, // ro
        "Tovább"sv, // hu
    },
    {
        "Motion"sv, // en
        "Movimiento"sv, // es
        "Mouvement"sv, // fr
        "Качка"sv, // ru
        "Bewegung"sv, // de
        "Movimento"sv, // pt
        "Moto"sv, // it
        "Beweging"sv, // nl
        "Bevegelse"sv, // nb
        "Rörelse"sv, // sv
        "Liike"sv, // fi
        "動揺"sv, // ja
        "동요"sv, // ko
        "Ruch"sv, // pl
        "Хитавиця"sv, // uk
        "Hareket"sv, // tr
        "الحركة"sv, // ar
        "Κίνηση"sv, // el
        "摇动"sv, // zh
        "حرکت"sv, // fa
        "Кретање"sv, // sr
        "Pohyb"sv, // cs
        "Mișcare"sv, // ro
        "Mozgás"sv, // hu
    },
    {
        "Motor yacht"sv, // en
        "Yate a motor"sv, // es
        "Yacht à moteur"sv, // fr
        "Моторная яхта"sv, // ru
        "Motoryacht"sv, // de
        "Iate a motor"sv, // pt
        "Yacht a motore"sv, // it
        "Motorjacht"sv, // nl
        "Motoryacht"sv, // nb
        "Motoryacht"sv, // sv
        "Moottorijahti"sv, // fi
        "モーターヨット"sv, // ja
        "모터 요트"sv, // ko
        "Jacht motorowy"sv, // pl
        "Моторна яхта"sv, // uk
        "Motor yat"sv, // tr
        "يخت بمحرك"sv, // ar
        "Θαλαμηγός"sv, // el
        "机动游艇"sv, // zh
        "کشتی تفریحی موتوری"sv, // fa
        "Моторна јахта"sv, // sr
        "Motorová jachta"sv, // cs
        "Iaht cu motor"sv, // ro
        "Motoros jacht"sv, // hu
    },
    {
        "Motorboat"sv, // en
        "Lancha a motor"sv, // es
        "Bateau à moteur"sv, // fr
        "Катер"sv, // ru
        "Motorboot"sv, // de
        "Lancha"sv, // pt
        "Motoscafo"sv, // it
        "Motorboot"sv, // nl
        "Motorbåt"sv, // nb
        "Motorbåt"sv, // sv
        "Moottorivene"sv, // fi
        "モーターボート"sv, // ja
        "모터보트"sv, // ko
        "Motorówka"sv, // pl
        "Катер"sv, // uk
        "Motorlu tekne"sv, // tr
        "قارب بمحرك"sv, // ar
        "Μηχανοκίνητο"sv, // el
        "摩托艇"sv, // zh
        "قایق موتوری"sv, // fa
        "Моторни чамац"sv, // sr
        "Motorový člun"sv, // cs
        "Barcă cu motor"sv, // ro
        "Motorcsónak"sv, // hu
    },
    {
        "Move mark"sv, // en
        "Mover marca"sv, // es
        "Déplacer"sv, // fr
        "Переместить"sv, // ru
        "Verschieben"sv, // de
        "Mover marca"sv, // pt
        "Sposta segno"sv, // it
        "Verplaatsen"sv, // nl
        "Flytt merket"sv, // nb
        "Flytta märket"sv, // sv
        "Siirrä merkki"sv, // fi
        "マーク移動"sv, // ja
        "표시 이동"sv, // ko
        "Przesuń znak"sv, // pl
        "Перемістити"sv, // uk
        "İşareti taşı"sv, // tr
        "نقل العلامة"sv, // ar
        "Μετακίνηση"sv, // el
        "移动标记"sv, // zh
        "جابه‌جایی نشانه"sv, // fa
        "Помери ознаку"sv, // sr
        "Přesunout"sv, // cs
        "Mută marcajul"sv, // ro
        "Áthelyezés"sv, // hu
    },
    {
        "My boat"sv, // en
        "Mi barco"sv, // es
        "Mon bateau"sv, // fr
        "Моё судно"sv, // ru
        "Mein Boot"sv, // de
        "Meu barco"sv, // pt
        "La mia barca"sv, // it
        "Mijn boot"sv, // nl
        "Min båt"sv, // nb
        "Min båt"sv, // sv
        "Veneeni"sv, // fi
        "自船"sv, // ja
        "내 선박"sv, // ko
        "Moja łódź"sv, // pl
        "Моє судно"sv, // uk
        "Teknem"sv, // tr
        "قاربي"sv, // ar
        "Το σκάφος μου"sv, // el
        "我的船舶"sv, // zh
        "قایق من"sv, // fa
        "Мој брод"sv, // sr
        "Moje loď"sv, // cs
        "Barca mea"sv, // ro
        "Hajóm"sv, // hu
    },
    {
        "NOAA online tiles"sv, // en
        "Teselas NOAA en línea"sv, // es
        "Tuiles NOAA en ligne"sv, // fr
        "Онлайн-тайлы NOAA"sv, // ru
        "NOAA-Onlinekacheln"sv, // de
        "Mosaicos NOAA online"sv, // pt
        "Tasselli NOAA online"sv, // it
        "Online NOAA-tegels"sv, // nl
        "NOAA-nettfliser"sv, // nb
        "NOAA-rutor online"sv, // sv
        "NOAA-verkkotiilet"sv, // fi
        "NOAAオンラインタイル"sv, // ja
        "NOAA 온라인 타일"sv, // ko
        "Kafelki NOAA online"sv, // pl
        "Онлайн-тайли NOAA"sv, // uk
        "NOAA çevrimiçi karolar"sv, // tr
        "بلاطات NOAA عبر الإنترنت"sv, // ar
        "Πλακίδια NOAA online"sv, // el
        "NOAA 在线瓦片"sv, // zh
        "کاشی‌های آنلاین NOAA"sv, // fa
        "NOAA плочице на мрежи"sv, // sr
        "Dlaždice NOAA online"sv, // cs
        "Dale NOAA online"sv, // ro
        "NOAA online csempék"sv, // hu
    },
    {
        "Name"sv, // en
        "Nombre"sv, // es
        "Nom"sv, // fr
        "Имя"sv, // ru
        "Name"sv, // de
        "Nome"sv, // pt
        "Nome"sv, // it
        "Naam"sv, // nl
        "Navn"sv, // nb
        "Namn"sv, // sv
        "Nimi"sv, // fi
        "名前"sv, // ja
        "이름"sv, // ko
        "Nazwa"sv, // pl
        "Назва"sv, // uk
        "Ad"sv, // tr
        "الاسم"sv, // ar
        "Όνομα"sv, // el
        "名称"sv, // zh
        "نام"sv, // fa
        "Име"sv, // sr
        "Název"sv, // cs
        "Nume"sv, // ro
        "Név"sv, // hu
    },
    {
        "Nautical charts"sv, // en
        "Cartas náuticas"sv, // es
        "Cartes marines"sv, // fr
        "Морские карты"sv, // ru
        "Seekarten"sv, // de
        "Cartas náuticas"sv, // pt
        "Carte nautiche"sv, // it
        "Zeekaarten"sv, // nl
        "Sjøkart"sv, // nb
        "Sjökort"sv, // sv
        "Merikartat"sv, // fi
        "海図"sv, // ja
        "해도"sv, // ko
        "Mapy morskie"sv, // pl
        "Морські карти"sv, // uk
        "Deniz haritaları"sv, // tr
        "الخرائط البحرية"sv, // ar
        "Ναυτικοί χάρτες"sv, // el
        "海图"sv, // zh
        "نقشه‌های دریایی"sv, // fa
        "Поморске карте"sv, // sr
        "Námořní mapy"sv, // cs
        "Hărți nautice"sv, // ro
        "Tengeri térképek"sv, // hu
    },
    {
        "Nearest land"sv, // en
        "Tierra más cercana"sv, // es
        "Terre la plus proche"sv, // fr
        "Ближайшая суша"sv, // ru
        "Nächstes Land"sv, // de
        "Terra mais próxima"sv, // pt
        "Terra più vicina"sv, // it
        "Dichtstbijzijnde land"sv, // nl
        "Nærmeste land"sv, // nb
        "Närmaste land"sv, // sv
        "Lähin maa"sv, // fi
        "最寄りの陸地"sv, // ja
        "가장 가까운 육지"sv, // ko
        "Najbliższy ląd"sv, // pl
        "Найближча суша"sv, // uk
        "En yakın kara"sv, // tr
        "أقرب يابسة"sv, // ar
        "Πλησιέστερη ξηρά"sv, // el
        "最近陆地"sv, // zh
        "نزدیک‌ترین خشکی"sv, // fa
        "Најближе копно"sv, // sr
        "Nejbližší pevnina"sv, // cs
        "Cel mai apropiat uscat"sv, // ro
        "Legközelebbi part"sv, // hu
    },
    {
        "Network"sv, // en
        "Red"sv, // es
        "Réseau"sv, // fr
        "Сеть"sv, // ru
        "Netzwerk"sv, // de
        "Rede"sv, // pt
        "Rete"sv, // it
        "Netwerk"sv, // nl
        "Nettverk"sv, // nb
        "Nätverk"sv, // sv
        "Verkko"sv, // fi
        "ネットワーク"sv, // ja
        "네트워크"sv, // ko
        "Sieć"sv, // pl
        "Мережа"sv, // uk
        "Ağ"sv, // tr
        "الشبكة"sv, // ar
        "Δίκτυο"sv, // el
        "网络"sv, // zh
        "شبکه"sv, // fa
        "Мрежа"sv, // sr
        "Síť"sv, // cs
        "Rețea"sv, // ro
        "Hálózat"sv, // hu
    },
    {
        "New"sv, // en
        "Nueva"sv, // es
        "Nouvelle"sv, // fr
        "Создать"sv, // ru
        "Neu"sv, // de
        "Nova"sv, // pt
        "Nuova"sv, // it
        "Nieuw"sv, // nl
        "Ny"sv, // nb
        "Ny"sv, // sv
        "Uusi"sv, // fi
        "新規"sv, // ja
        "신규"sv, // ko
        "Nowa"sv, // pl
        "Створити"sv, // uk
        "Yeni"sv, // tr
        "جديد"sv, // ar
        "Νέα"sv, // el
        "新建"sv, // zh
        "جدید"sv, // fa
        "Нова"sv, // sr
        "Nová"sv, // cs
        "Nouă"sv, // ro
        "Új"sv, // hu
    },
    {
        "Next"sv, // en
        "Siguiente"sv, // es
        "Suivant"sv, // fr
        "Далее"sv, // ru
        "Weiter"sv, // de
        "Seguinte"sv, // pt
        "Avanti"sv, // it
        "Volgende"sv, // nl
        "Neste"sv, // nb
        "Nästa"sv, // sv
        "Seuraava"sv, // fi
        "次へ"sv, // ja
        "다음"sv, // ko
        "Dalej"sv, // pl
        "Далі"sv, // uk
        "İleri"sv, // tr
        "التالي"sv, // ar
        "Επόμενο"sv, // el
        "下一步"sv, // zh
        "بعدی"sv, // fa
        "Даље"sv, // sr
        "Další"sv, // cs
        "Înainte"sv, // ro
        "Tovább"sv, // hu
    },
    {
        "Next object"sv, // en
        "Otro objeto"sv, // es
        "Objet suivant"sv, // fr
        "След. объект"sv, // ru
        "Nächstes Objekt"sv, // de
        "Próximo objeto"sv, // pt
        "Altro oggetto"sv, // it
        "Volgend object"sv, // nl
        "Neste objekt"sv, // nb
        "Nästa objekt"sv, // sv
        "Seuraava kohde"sv, // fi
        "次の対象"sv, // ja
        "다음 객체"sv, // ko
        "Kolejny obiekt"sv, // pl
        "Наст. об’єкт"sv, // uk
        "Sonraki nesne"sv, // tr
        "العنصر التالي"sv, // ar
        "Επόμενο στοιχείο"sv, // el
        "下一对象"sv, // zh
        "شیء بعدی"sv, // fa
        "Следећи објекат"sv, // sr
        "Další objekt"sv, // cs
        "Obiect următor"sv, // ro
        "Következő elem"sv, // hu
    },
    {
        "Night"sv, // en
        "Noche"sv, // es
        "Nuit"sv, // fr
        "Ночь"sv, // ru
        "Nacht"sv, // de
        "Noite"sv, // pt
        "Notte"sv, // it
        "Nacht"sv, // nl
        "Natt"sv, // nb
        "Natt"sv, // sv
        "Yö"sv, // fi
        "夜"sv, // ja
        "야간"sv, // ko
        "Noc"sv, // pl
        "Ніч"sv, // uk
        "Gece"sv, // tr
        "ليل"sv, // ar
        "Νύχτα"sv, // el
        "夜间"sv, // zh
        "شب"sv, // fa
        "Ноћ"sv, // sr
        "Noc"sv, // cs
        "Noapte"sv, // ro
        "Éjszaka"sv, // hu
    },
    {
        "Night shadow"sv, // en
        "Sombra nocturna"sv, // es
        "Ombre de la nuit"sv, // fr
        "Ночная тень"sv, // ru
        "Nachtseite"sv, // de
        "Sombra da noite"sv, // pt
        "Ombra notturna"sv, // it
        "Nachtschaduw"sv, // nl
        "Nattskygge"sv, // nb
        "Nattskugga"sv, // sv
        "Yön varjo"sv, // fi
        "夜の影"sv, // ja
        "밤 그림자"sv, // ko
        "Cień nocy"sv, // pl
        "Нічна тінь"sv, // uk
        "Gece gölgesi"sv, // tr
        "ظل الليل"sv, // ar
        "Σκιά της νύχτας"sv, // el
        "夜间阴影"sv, // zh
        "سایهٔ شب"sv, // fa
        "Ноћна сенка"sv, // sr
        "Noční stín"sv, // cs
        "Umbra nopții"sv, // ro
        "Éjszakai árnyék"sv, // hu
    },
    {
        "No chart layers registered"sv, // en
        "No hay capas"sv, // es
        "Aucun calque"sv, // fr
        "Нет слоёв"sv, // ru
        "Keine Kartenebenen"sv, // de
        "Sem camadas"sv, // pt
        "Nessun livello"sv, // it
        "Geen kaartlagen"sv, // nl
        "Ingen kartlag"sv, // nb
        "Inga kartlager"sv, // sv
        "Ei karttatasoja"sv, // fi
        "レイヤーなし"sv, // ja
        "레이어 없음"sv, // ko
        "Brak warstw"sv, // pl
        "Немає шарів"sv, // uk
        "Katman yok"sv, // tr
        "لا توجد طبقات"sv, // ar
        "Χωρίς επίπεδα"sv, // el
        "无图层"sv, // zh
        "لایه‌ای نیست"sv, // fa
        "Нема слојева"sv, // sr
        "Žádné vrstvy"sv, // cs
        "Fără straturi"sv, // ro
        "Nincsenek rétegek"sv, // hu
    },
    {
        "No charts here"sv, // en
        "No hay cartas en esta zona"sv, // es
        "Aucune carte ici"sv, // fr
        "Здесь нет карт"sv, // ru
        "Keine Karten hier"sv, // de
        "Sem cartas aqui"sv, // pt
        "Nessuna carta qui"sv, // it
        "Hier zijn geen kaarten"sv, // nl
        "Ingen kart her"sv, // nb
        "Inga sjökort här"sv, // sv
        "Ei karttoja tässä"sv, // fi
        "この地点に海図はありません"sv, // ja
        "이곳에 해도가 없습니다"sv, // ko
        "Brak map tutaj"sv, // pl
        "Тут немає карт"sv, // uk
        "Burada harita yok"sv, // tr
        "لا خرائط هنا"sv, // ar
        "Δεν υπάρχουν χάρτες εδώ"sv, // el
        "此处没有海图"sv, // zh
        "اینجا نقشه‌ای نیست"sv, // fa
        "Овде нема карата"sv, // sr
        "Zde nejsou mapy"sv, // cs
        "Nu sunt hărți aici"sv, // ro
        "Itt nincs térkép"sv, // hu
    },
    {
        "No charts in this folder"sv, // en
        "No hay cartas en esta carpeta"sv, // es
        "Aucune carte ici"sv, // fr
        "В этой папке нет карт"sv, // ru
        "Keine Karten in diesem Ordner"sv, // de
        "Sem cartas nesta pasta"sv, // pt
        "Nessuna carta qui"sv, // it
        "Geen kaarten in deze map"sv, // nl
        "Ingen kart i mappen"sv, // nb
        "Inga sjökort i mappen"sv, // sv
        "Kansiossa ei ole karttoja"sv, // fi
        "このフォルダーに海図はありません"sv, // ja
        "이 폴더에 해도가 없습니다"sv, // ko
        "Brak map w folderze"sv, // pl
        "У цій теці немає карт"sv, // uk
        "Klasörde harita yok"sv, // tr
        "لا خرائط في هذا المجلد"sv, // ar
        "Δεν υπάρχουν χάρτες εδώ"sv, // el
        "此文件夹中没有海图"sv, // zh
        "نقشه‌ای در این پوشه نیست"sv, // fa
        "Нема карата у фасцикли"sv, // sr
        "Ve složce nejsou mapy"sv, // cs
        "Nu sunt hărți în dosar"sv, // ro
        "A mappában nincs térkép"sv, // hu
    },
    {
        "No closing speed"sv, // en
        "Sin avance"sv, // es
        "Pas de progrès"sv, // fr
        "Нет сближения"sv, // ru
        "Keine Annäherung"sv, // de
        "Sem avanço"sv, // pt
        "Nessun progresso"sv, // it
        "Geen voortgang"sv, // nl
        "Ingen fremdrift"sv, // nb
        "Ingen framdrift"sv, // sv
        "Ei lähesty"sv, // fi
        "接近なし"sv, // ja
        "접근 없음"sv, // ko
        "Brak postępu"sv, // pl
        "Немає зближення"sv, // uk
        "Yaklaşmıyor"sv, // tr
        "لا اقتراب"sv, // ar
        "Χωρίς πρόοδο"sv, // el
        "未接近"sv, // zh
        "نزدیک نمی‌شود"sv, // fa
        "Без напретка"sv, // sr
        "Bez přiblížení"sv, // cs
        "Fără apropiere"sv, // ro
        "Nem közeledik"sv, // hu
    },
    {
        "No contour"sv, // en
        "Sin isóbata"sv, // es
        "Sans isobathe"sv, // fr
        "Нет изобаты"sv, // ru
        "Keine Kontur"sv, // de
        "Sem isóbata"sv, // pt
        "Nessuna isobata"sv, // it
        "Geen contour"sv, // nl
        "Ingen kontur"sv, // nb
        "Ingen kontur"sv, // sv
        "Ei käyrää"sv, // fi
        "等深線なし"sv, // ja
        "등심선 없음"sv, // ko
        "Brak izobaty"sv, // pl
        "Немає ізобати"sv, // uk
        "Kontur yok"sv, // tr
        "لا خط عمق"sv, // ar
        "Χωρίς ισοβαθή"sv, // el
        "无等深线"sv, // zh
        "بدون منحنی"sv, // fa
        "Нема изобате"sv, // sr
        "Bez izobaty"sv, // cs
        "Fără izobată"sv, // ro
        "Nincs mélységvonal"sv, // hu
    },
    {
        "No detailed nautical charts installed."sv, // en
        "No hay cartas náuticas detalladas instaladas."sv, // es
        "Aucune carte marine détaillée installée."sv, // fr
        "Подробные морские карты не установлены."sv, // ru
        "Keine detaillierten Seekarten installiert."sv, // de
        "Nenhuma carta náutica detalhada instalada."sv, // pt
        "Nessuna carta nautica dettagliata installata."sv, // it
        "Geen gedetailleerde zeekaarten geïnstalleerd."sv, // nl
        "Ingen detaljerte sjøkart installert."sv, // nb
        "Inga detaljerade sjökort installerade."sv, // sv
        "Tarkkoja merikarttoja ei ole asennettu."sv, // fi
        "詳細な海図は未導入です。"sv, // ja
        "설치된 상세 해도가 없습니다."sv, // ko
        "Brak szczegółowych map morskich."sv, // pl
        "Детальні морські карти не встановлено."sv, // uk
        "Ayrıntılı deniz haritası yüklü değil."sv, // tr
        "لا توجد خرائط بحرية مفصلة مثبتة."sv, // ar
        "Δεν υπάρχουν λεπτομερείς ναυτικοί χάρτες."sv, // el
        "尚未安装详细海图。"sv, // zh
        "نقشه دریایی دقیق نصب نشده است."sv, // fa
        "Нема детаљних наутичких карата."sv, // sr
        "Podrobné námořní mapy nejsou nainstalovány."sv, // cs
        "Nu sunt instalate hărți nautice detaliate."sv, // ro
        "Nincs részletes hajózási térkép telepítve."sv, // hu
    },
    {
        "No matching products"sv, // en
        "No hay cartas coincidentes"sv, // es
        "Aucun résultat"sv, // fr
        "Ничего не найдено"sv, // ru
        "Keine passenden Karten"sv, // de
        "Nenhum resultado"sv, // pt
        "Nessun risultato"sv, // it
        "Geen resultaten"sv, // nl
        "Ingen treff"sv, // nb
        "Inga träffar"sv, // sv
        "Ei tuloksia"sv, // fi
        "該当する海図がありません"sv, // ja
        "검색 결과 없음"sv, // ko
        "Brak wyników"sv, // pl
        "Нічого не знайдено"sv, // uk
        "Sonuç bulunamadı"sv, // tr
        "لا نتائج مطابقة"sv, // ar
        "Κανένα αποτέλεσμα"sv, // el
        "未找到匹配的海图"sv, // zh
        "نتیجه‌ای یافت نشد"sv, // fa
        "Нема резултата"sv, // sr
        "Žádné výsledky"sv, // cs
        "Niciun rezultat"sv, // ro
        "Nincs találat"sv, // hu
    },
    {
        "No passage found"sv, // en
        "Sin ruta"sv, // es
        "Aucun passage"sv, // fr
        "Нет прохода"sv, // ru
        "Kein Weg"sv, // de
        "Sem passagem"sv, // pt
        "Nessun passaggio"sv, // it
        "Geen doorgang"sv, // nl
        "Ingen passasje"sv, // nb
        "Ingen passage"sv, // sv
        "Ei reittiä"sv, // fi
        "航路なし"sv, // ja
        "항로 없음"sv, // ko
        "Brak przejścia"sv, // pl
        "Немає проходу"sv, // uk
        "Geçiş yok"sv, // tr
        "لا ممر"sv, // ar
        "Δεν βρέθηκε πέρασμα"sv, // el
        "未找到航线"sv, // zh
        "مسیری نیست"sv, // fa
        "Нема пролаза"sv, // sr
        "Bez průjezdu"sv, // cs
        "Fără trecere"sv, // ro
        "Nincs útvonal"sv, // hu
    },
    {
        "No prepared stations in view"sv, // en
        "Sin estaciones preparadas a la vista"sv, // es
        "Aucune station prête en vue"sv, // fr
        "Нет готовых станций в поле зрения"sv, // ru
        "Keine vorbereiteten Stationen in Sicht"sv, // de
        "Sem estações preparadas à vista"sv, // pt
        "Nessuna stazione pronta in vista"sv, // it
        "Geen voorbereide stations in beeld"sv, // nl
        "Ingen klargjorte stasjoner i bildet"sv, // nb
        "Inga klara stationer i bild"sv, // sv
        "Ei valmiita asemia näkyvissä"sv, // fi
        "範囲内に準備済みの観測所なし"sv, // ja
        "화면에 준비된 관측소 없음"sv, // ko
        "Brak gotowych stacji w widoku"sv, // pl
        "Немає готових станцій у полі зору"sv, // uk
        "Görünümde hazır istasyon yok"sv, // tr
        "لا محطات جاهزة في العرض"sv, // ar
        "Δεν υπάρχουν έτοιμοι σταθμοί"sv, // el
        "视图中无已准备的站点"sv, // zh
        "ایستگاه آماده‌ای در دید نیست"sv, // fa
        "Нема спремних станица у приказу"sv, // sr
        "V záběru nejsou připravené stanice"sv, // cs
        "Nicio stație pregătită în vedere"sv, // ro
        "Nincs előkészített állomás a nézetben"sv, // hu
    },
    {
        "No regions available"sv, // en
        "No hay regiones disponibles"sv, // es
        "Aucune zone disponible"sv, // fr
        "Нет доступных районов"sv, // ru
        "Keine Regionen verfügbar"sv, // de
        "Nenhuma região disponível"sv, // pt
        "Nessuna zona disponibile"sv, // it
        "Geen gebieden beschikbaar"sv, // nl
        "Ingen områder tilgjengelige"sv, // nb
        "Inga områden tillgängliga"sv, // sv
        "Ei alueita saatavilla"sv, // fi
        "選べる海域がありません"sv, // ja
        "사용 가능한 해역 없음"sv, // ko
        "Brak dostępnych obszarów"sv, // pl
        "Немає доступних районів"sv, // uk
        "Kullanılabilir bölge yok"sv, // tr
        "لا مناطق متاحة"sv, // ar
        "Δεν υπάρχουν περιοχές"sv, // el
        "没有可用区域"sv, // zh
        "منطقه‌ای در دسترس نیست"sv, // fa
        "Нема доступних подручја"sv, // sr
        "Žádné dostupné oblasti"sv, // cs
        "Nu sunt regiuni disponibile"sv, // ro
        "Nincs elérhető régió"sv, // hu
    },
    {
        "North America"sv, // en
        "Norteamérica"sv, // es
        "Amérique du Nord"sv, // fr
        "Северная Америка"sv, // ru
        "Nordamerika"sv, // de
        "América do Norte"sv, // pt
        "America del Nord"sv, // it
        "Noord-Amerika"sv, // nl
        "Nord-Amerika"sv, // nb
        "Nordamerika"sv, // sv
        "Pohjois-Amerikka"sv, // fi
        "北米"sv, // ja
        "북아메리카"sv, // ko
        "Ameryka Północna"sv, // pl
        "Північна Америка"sv, // uk
        "Kuzey Amerika"sv, // tr
        "أمريكا الشمالية"sv, // ar
        "Βόρεια Αμερική"sv, // el
        "北美洲"sv, // zh
        "آمریکای شمالی"sv, // fa
        "Северна Америка"sv, // sr
        "Severní Amerika"sv, // cs
        "America de Nord"sv, // ro
        "Észak-Amerika"sv, // hu
    },
    {
        "North up"sv, // en
        "Norte arriba"sv, // es
        "Nord en haut"sv, // fr
        "Север вверху"sv, // ru
        "Norden oben"sv, // de
        "Norte para cima"sv, // pt
        "Nord in alto"sv, // it
        "Noorden boven"sv, // nl
        "Nord opp"sv, // nb
        "Norr uppåt"sv, // sv
        "Pohjoinen ylös"sv, // fi
        "北を上"sv, // ja
        "북쪽 위로"sv, // ko
        "Północ u góry"sv, // pl
        "Північ угорі"sv, // uk
        "Kuzey yukarı"sv, // tr
        "الشمال للأعلى"sv, // ar
        "Βορράς επάνω"sv, // el
        "北向上"sv, // zh
        "شمال بالا"sv, // fa
        "Север горе"sv, // sr
        "Sever nahoře"sv, // cs
        "Nordul sus"sv, // ro
        "Észak felül"sv, // hu
    },
    {
        "Not enough space. Remove packs or change drive."sv, // en
        "Falta espacio. Quita cartas o cambia de disco."sv, // es
        "Espace insuffisant. Retirez des cartes ou changez de disque."sv, // fr
        "Мало места. Уберите карты или смените диск."sv, // ru
        "Zu wenig Platz. Auswahl verkleinern."sv, // de
        "Pouco espaço. Remova cartas ou troque de disco."sv, // pt
        "Spazio insufficiente. Rimuovi carte o cambia disco."sv, // it
        "Te weinig ruimte. Verwijder kaarten of wissel van schijf."sv, // nl
        "Lite plass. Fjern kart eller bytt disk."sv, // nb
        "Ont om plats. Ta bort sjökort eller byt disk."sv, // sv
        "Tila ei riitä. Poista karttoja tai vaihda asemaa."sv, // fi
        "容量不足です。海図を減らすか保存先を変更してください。"sv, // ja
        "공간이 부족합니다. 해도를 빼거나 드라이브를 바꾸세요."sv, // ko
        "Za mało miejsca. Usuń mapy lub zmień dysk."sv, // pl
        "Бракує місця. Вилучіть карти або змініть диск."sv, // uk
        "Alan yetersiz. Harita kaldırın veya diski değiştirin."sv, // tr
        "المساحة غير كافية. أزل خرائط أو غيّر القرص."sv, // ar
        "Λίγος χώρος. Αφαιρέστε χάρτες ή αλλάξτε δίσκο."sv, // el
        "空间不足。请减少海图或更换磁盘。"sv, // zh
        "فضا کم است. نقشه‌ها را کم یا دیسک را عوض کنید."sv, // fa
        "Мало места. Уклоните карте или промените диск."sv, // sr
        "Málo místa. Odeberte mapy nebo změňte disk."sv, // cs
        "Spațiu insuficient. Eliminați hărți sau schimbați discul."sv, // ro
        "Kevés hely. Töröljön térképeket vagy váltson meghajtót."sv, // hu
    },
    {
        "Notice"sv, // en
        "Aviso"sv, // es
        "Avis"sv, // fr
        "Извещение"sv, // ru
        "Hinweis"sv, // de
        "Aviso"sv, // pt
        "Avviso"sv, // it
        "Bericht"sv, // nl
        "Melding"sv, // nb
        "Meddelande"sv, // sv
        "Tiedote"sv, // fi
        "通報"sv, // ja
        "공지"sv, // ko
        "Uwaga"sv, // pl
        "Повідомлення"sv, // uk
        "Bildirim"sv, // tr
        "إشعار"sv, // ar
        "Αγγελία"sv, // el
        "通知"sv, // zh
        "اطلاعیه"sv, // fa
        "Обавештење"sv, // sr
        "Oznámení"sv, // cs
        "Aviz"sv, // ro
        "Értesítés"sv, // hu
    },
    {
        "Off"sv, // en
        "Desactivado"sv, // es
        "Désactivé"sv, // fr
        "Выкл."sv, // ru
        "Aus"sv, // de
        "Desativado"sv, // pt
        "Disattivato"sv, // it
        "Uit"sv, // nl
        "Av"sv, // nb
        "Av"sv, // sv
        "Pois"sv, // fi
        "オフ"sv, // ja
        "꺼짐"sv, // ko
        "Wył."sv, // pl
        "Вимк."sv, // uk
        "Kapalı"sv, // tr
        "متوقف"sv, // ar
        "Ανενεργό"sv, // el
        "关闭"sv, // zh
        "خاموش"sv, // fa
        "Искљ."sv, // sr
        "Vypnuto"sv, // cs
        "Oprit"sv, // ro
        "Ki"sv, // hu
    },
    {
        "Off track"sv, // en
        "Fuera de ruta"sv, // es
        "Hors route"sv, // fr
        "Вне курса"sv, // ru
        "Abweichung"sv, // de
        "Fora da rota"sv, // pt
        "Fuori rotta"sv, // it
        "Uit koers"sv, // nl
        "Ute av kurs"sv, // nb
        "Ur kurs"sv, // sv
        "Pois reitiltä"sv, // fi
        "航路外"sv, // ja
        "항로 이탈"sv, // ko
        "Poza trasą"sv, // pl
        "Поза курсом"sv, // uk
        "Rota dışı"sv, // tr
        "خارج المسار"sv, // ar
        "Εκτός πορείας"sv, // el
        "偏航"sv, // zh
        "خارج مسیر"sv, // fa
        "Ван руте"sv, // sr
        "Mimo trasu"sv, // cs
        "În afara rutei"sv, // ro
        "Letérés"sv, // hu
    },
    {
        "Offline"sv, // en
        "Sin conexión"sv, // es
        "Hors ligne"sv, // fr
        "Без сети"sv, // ru
        "Offline"sv, // de
        "Sem ligação"sv, // pt
        "Non in linea"sv, // it
        "Offline"sv, // nl
        "Frakoblet"sv, // nb
        "Frånkopplad"sv, // sv
        "Ei verkkoa"sv, // fi
        "オフライン"sv, // ja
        "오프라인"sv, // ko
        "Bez sieci"sv, // pl
        "Без мережі"sv, // uk
        "Çevrimdışı"sv, // tr
        "دون اتصال"sv, // ar
        "Εκτός σύνδεσης"sv, // el
        "离线"sv, // zh
        "آفلاین"sv, // fa
        "Ван мреже"sv, // sr
        "Bez připojení"sv, // cs
        "Deconectat"sv, // ro
        "Kapcsolat nélkül"sv, // hu
    },
    {
        "Offline for this session"sv, // en
        "Sin conexión en esta sesión"sv, // es
        "Session hors ligne"sv, // fr
        "Сеанс без сети"sv, // ru
        "Diese Sitzung ist offline"sv, // de
        "Sessão sem ligação"sv, // pt
        "Sessione senza rete"sv, // it
        "Deze sessie offline"sv, // nl
        "Frakoblet i økten"sv, // nb
        "Frånkopplad denna gång"sv, // sv
        "Istunto ilman verkkoa"sv, // fi
        "今回はオフライン"sv, // ja
        "이번 세션은 오프라인"sv, // ko
        "Sesja bez sieci"sv, // pl
        "Сеанс без мережі"sv, // uk
        "Bu oturum çevrimdışı"sv, // tr
        "دون اتصال لهذه الجلسة"sv, // ar
        "Συνεδρία χωρίς σύνδεση"sv, // el
        "本次离线"sv, // zh
        "این نشست آفلاین"sv, // fa
        "Сесија ван мреже"sv, // sr
        "Nyní bez připojení"sv, // cs
        "Sesiune fără rețea"sv, // ro
        "Most kapcsolat nélkül"sv, // hu
    },
    {
        "On"sv, // en
        "Activado"sv, // es
        "Activé"sv, // fr
        "Вкл."sv, // ru
        "Ein"sv, // de
        "Ativado"sv, // pt
        "Attivato"sv, // it
        "Aan"sv, // nl
        "På"sv, // nb
        "På"sv, // sv
        "Päällä"sv, // fi
        "オン"sv, // ja
        "켜짐"sv, // ko
        "Wł."sv, // pl
        "Увімк."sv, // uk
        "Açık"sv, // tr
        "مفعّل"sv, // ar
        "Ενεργό"sv, // el
        "开启"sv, // zh
        "روشن"sv, // fa
        "Укљ."sv, // sr
        "Zapnuto"sv, // cs
        "Pornit"sv, // ro
        "Be"sv, // hu
    },
    {
        "On disk"sv, // en
        "En disco"sv, // es
        "Sur disque"sv, // fr
        "На диске"sv, // ru
        "Auf dem Datenträger"sv, // de
        "No disco"sv, // pt
        "Su disco"sv, // it
        "Op schijf"sv, // nl
        "På disk"sv, // nb
        "På disk"sv, // sv
        "Levyllä"sv, // fi
        "ディスク使用量"sv, // ja
        "디스크 사용량"sv, // ko
        "Na dysku"sv, // pl
        "На диску"sv, // uk
        "Diskte"sv, // tr
        "على القرص"sv, // ar
        "Στον δίσκο"sv, // el
        "磁盘占用"sv, // zh
        "روی دیسک"sv, // fa
        "На диску"sv, // sr
        "Na disku"sv, // cs
        "Pe disc"sv, // ro
        "Lemezen"sv, // hu
    },
    {
        "Online"sv, // en
        "En línea"sv, // es
        "En ligne"sv, // fr
        "В сети"sv, // ru
        "Online"sv, // de
        "Com ligação"sv, // pt
        "In linea"sv, // it
        "Online"sv, // nl
        "Tilkoblet"sv, // nb
        "Ansluten"sv, // sv
        "Verkossa"sv, // fi
        "オンライン"sv, // ja
        "온라인"sv, // ko
        "W sieci"sv, // pl
        "У мережі"sv, // uk
        "Çevrimiçi"sv, // tr
        "متصل"sv, // ar
        "Σε σύνδεση"sv, // el
        "在线"sv, // zh
        "آنلاین"sv, // fa
        "На мрежи"sv, // sr
        "Připojeno"sv, // cs
        "Conectat"sv, // ro
        "Kapcsolódva"sv, // hu
    },
    {
        "Online for this session"sv, // en
        "Con conexión en esta sesión"sv, // es
        "Session en ligne"sv, // fr
        "Сеанс в сети"sv, // ru
        "Diese Sitzung ist online"sv, // de
        "Sessão com ligação"sv, // pt
        "Sessione in linea"sv, // it
        "Deze sessie online"sv, // nl
        "Tilkoblet i økten"sv, // nb
        "Ansluten denna gång"sv, // sv
        "Istunto verkossa"sv, // fi
        "今回はオンライン"sv, // ja
        "이번 세션은 온라인"sv, // ko
        "Sesja w sieci"sv, // pl
        "Сеанс у мережі"sv, // uk
        "Bu oturum çevrimiçi"sv, // tr
        "متصل لهذه الجلسة"sv, // ar
        "Συνεδρία με σύνδεση"sv, // el
        "本次在线"sv, // zh
        "این نشست آنلاین"sv, // fa
        "Сесија на мрежи"sv, // sr
        "Nyní připojeno"sv, // cs
        "Sesiune conectată"sv, // ro
        "Most kapcsolódva"sv, // hu
    },
    {
        "Only"sv, // en
        "Solo"sv, // es
        "Seule"sv, // fr
        "Только"sv, // ru
        "Einzeln"sv, // de
        "Só esta"sv, // pt
        "Solo"sv, // it
        "Alleen"sv, // nl
        "Kun"sv, // nb
        "Endast"sv, // sv
        "Vain"sv, // fi
        "単独"sv, // ja
        "단독"sv, // ko
        "Tylko"sv, // pl
        "Лише"sv, // uk
        "Yalnız"sv, // tr
        "فقط"sv, // ar
        "Μόνο"sv, // el
        "单张"sv, // zh
        "فقط"sv, // fa
        "Само"sv, // sr
        "Pouze"sv, // cs
        "Doar"sv, // ro
        "Csak"sv, // hu
    },
    {
        "Original sheet"sv, // en
        "Hoja original"sv, // es
        "Feuille originale"sv, // fr
        "Исходный лист"sv, // ru
        "Originalblatt"sv, // de
        "Folha original"sv, // pt
        "Foglio originale"sv, // it
        "Origineel blad"sv, // nl
        "Originalt kartblad"sv, // nb
        "Originalblad"sv, // sv
        "Alkuperäinen lehti"sv, // fi
        "元の図"sv, // ja
        "원본 도면"sv, // ko
        "Oryginalny arkusz"sv, // pl
        "Оригінальний аркуш"sv, // uk
        "Özgün pafta"sv, // tr
        "اللوحة الأصلية"sv, // ar
        "Αρχικό φύλλο"sv, // el
        "原始图幅"sv, // zh
        "برگ اصلی"sv, // fa
        "Изворни лист"sv, // sr
        "Původní list"sv, // cs
        "Foaia originală"sv, // ro
        "Eredeti lap"sv, // hu
    },
    {
        "Other"sv, // en
        "Otro"sv, // es
        "Autre"sv, // fr
        "Другое"sv, // ru
        "Sonstiges"sv, // de
        "Outro"sv, // pt
        "Altro"sv, // it
        "Overig"sv, // nl
        "Annet"sv, // nb
        "Annat"sv, // sv
        "Muu"sv, // fi
        "その他"sv, // ja
        "기타"sv, // ko
        "Inny"sv, // pl
        "Інше"sv, // uk
        "Diğer"sv, // tr
        "أخرى"sv, // ar
        "Άλλο"sv, // el
        "其他"sv, // zh
        "سایر"sv, // fa
        "Остало"sv, // sr
        "Jiné"sv, // cs
        "Altele"sv, // ro
        "Egyéb"sv, // hu
    },
    {
        "Other folders"sv, // en
        "Otras carpetas"sv, // es
        "Autres dossiers"sv, // fr
        "Другие папки"sv, // ru
        "Andere Ordner"sv, // de
        "Outras pastas"sv, // pt
        "Altre cartelle"sv, // it
        "Andere mappen"sv, // nl
        "Andre mapper"sv, // nb
        "Andra mappar"sv, // sv
        "Muut kansiot"sv, // fi
        "他のフォルダー"sv, // ja
        "다른 폴더"sv, // ko
        "Inne foldery"sv, // pl
        "Інші теки"sv, // uk
        "Diğer klasörler"sv, // tr
        "مجلدات أخرى"sv, // ar
        "Άλλοι φάκελοι"sv, // el
        "其他文件夹"sv, // zh
        "پوشه‌های دیگر"sv, // fa
        "Остале фасцикле"sv, // sr
        "Další složky"sv, // cs
        "Alte dosare"sv, // ro
        "Más mappák"sv, // hu
    },
    {
        "Outside hull"sv, // en
        "Fuera del casco"sv, // es
        "Hors coque"sv, // fr
        "Вне корпуса"sv, // ru
        "Außerhalb des Rumpfs"sv, // de
        "Fora do casco"sv, // pt
        "Fuori scafo"sv, // it
        "Buiten de romp"sv, // nl
        "Utenfor skroget"sv, // nb
        "Utanför skrovet"sv, // sv
        "Rungon ulkopuolella"sv, // fi
        "船体の外"sv, // ja
        "선체 외부"sv, // ko
        "Poza kadłubem"sv, // pl
        "Поза корпусом"sv, // uk
        "Gövde dışında"sv, // tr
        "خارج الهيكل"sv, // ar
        "Εκτός γάστρας"sv, // el
        "船体外"sv, // zh
        "خارج از بدنه"sv, // fa
        "Ван трупа"sv, // sr
        "Mimo trup"sv, // cs
        "În afara cocii"sv, // ro
        "A hajótesten kívül"sv, // hu
    },
    {
        "Outside vessel dimensions"sv, // en
        "Fuera de los límites del barco"sv, // es
        "Hors des limites du bateau"sv, // fr
        "За пределами судна"sv, // ru
        "Außerhalb des Boots"sv, // de
        "Fora da embarcação"sv, // pt
        "Fuori dalla barca"sv, // it
        "Buiten de boot"sv, // nl
        "Utenfor båten"sv, // nb
        "Utanför båten"sv, // sv
        "Veneen ulkopuolella"sv, // fi
        "船の寸法外"sv, // ja
        "선박 범위 밖"sv, // ko
        "Poza obrysem łodzi"sv, // pl
        "За межами судна"sv, // uk
        "Tekne dışında"sv, // tr
        "خارج حدود القارب"sv, // ar
        "Εκτός σκάφους"sv, // el
        "超出船舶尺寸"sv, // zh
        "خارج از ابعاد قایق"sv, // fa
        "Ван пловила"sv, // sr
        "Mimo rozměry lodi"sv, // cs
        "În afara bărcii"sv, // ro
        "A hajón kívül"sv, // hu
    },
    {
        "Overhead"sv, // en
        "Superior"sv, // es
        "Hauteur"sv, // fr
        "Сверху"sv, // ru
        "Oberhalb"sv, // de
        "Superior"sv, // pt
        "In alto"sv, // it
        "Boven"sv, // nl
        "Høyde"sv, // nb
        "Höjd"sv, // sv
        "Ylävara"sv, // fi
        "上方"sv, // ja
        "상부"sv, // ko
        "Górny"sv, // pl
        "Верхній"sv, // uk
        "Üst"sv, // tr
        "علوي"sv, // ar
        "Ύψος"sv, // el
        "上方"sv, // zh
        "بالا"sv, // fa
        "Изнад"sv, // sr
        "Výška"sv, // cs
        "Deasupra"sv, // ro
        "Fent"sv, // hu
    },
    {
        "Overhead clearance"sv, // en
        "Margen superior"sv, // es
        "Marge en hauteur"sv, // fr
        "Запас по высоте"sv, // ru
        "Abstand nach oben"sv, // de
        "Folga superior"sv, // pt
        "Margine in altezza"sv, // it
        "Hoogtemarge"sv, // nl
        "Høydeklaring"sv, // nb
        "Höjdmarginal"sv, // sv
        "Korkeusvara"sv, // fi
        "上方余裕"sv, // ja
        "상부 여유"sv, // ko
        "Zapas wysokości"sv, // pl
        "Запас висоти"sv, // uk
        "Yükseklik payı"sv, // tr
        "الخلوص العلوي"sv, // ar
        "Περιθώριο ύψους"sv, // el
        "上方净空余量"sv, // zh
        "فاصله بالاسری"sv, // fa
        "Висинска резерва"sv, // sr
        "Výšková rezerva"sv, // cs
        "Marjă de înălțime"sv, // ro
        "Magassági tartalék"sv, // hu
    },
    {
        "Overlay"sv, // en
        "Superposición"sv, // es
        "Superposition"sv, // fr
        "Наложение"sv, // ru
        "Einblendung"sv, // de
        "Sobreposição"sv, // pt
        "Sovrapposizione"sv, // it
        "Overlay"sv, // nl
        "Overlegg"sv, // nb
        "Överlägg"sv, // sv
        "Peite"sv, // fi
        "重ね表示"sv, // ja
        "오버레이"sv, // ko
        "Nakładka"sv, // pl
        "Накладання"sv, // uk
        "Kaplama"sv, // tr
        "تراكب"sv, // ar
        "Επικάλυψη"sv, // el
        "叠加层"sv, // zh
        "همپوشانی"sv, // fa
        "Преклоп"sv, // sr
        "Překryv"sv, // cs
        "Suprapunere"sv, // ro
        "Fedvény"sv, // hu
    },
    {
        "Overview (generalized)"sv, // en
        "Vista general"sv, // es
        "Vue générale"sv, // fr
        "Обзор (обобщённый)"sv, // ru
        "Übersicht"sv, // de
        "Visão geral"sv, // pt
        "Panoramica"sv, // it
        "Overzicht"sv, // nl
        "Oversikt"sv, // nb
        "Översikt"sv, // sv
        "Yleiskuva"sv, // fi
        "概要"sv, // ja
        "개요"sv, // ko
        "Przegląd"sv, // pl
        "Огляд"sv, // uk
        "Genel görünüm"sv, // tr
        "نظرة عامة"sv, // ar
        "Επισκόπηση"sv, // el
        "概览"sv, // zh
        "نمای کلی"sv, // fa
        "Преглед"sv, // sr
        "Přehled"sv, // cs
        "Prezentare generală"sv, // ro
        "Áttekintés"sv, // hu
    },
    {
        "Overzoom"sv, // en
        "Zoom excesivo"sv, // es
        "Surzoom"sv, // fr
        "Сверхувеличение"sv, // ru
        "Überzoom"sv, // de
        "Zoom excessivo"sv, // pt
        "Zoom eccessivo"sv, // it
        "Overzoom"sv, // nl
        "Overzoom"sv, // nb
        "Överzoom"sv, // sv
        "Ylisuurennus"sv, // fi
        "過拡大"sv, // ja
        "과대 확대"sv, // ko
        "Nadmierny zoom"sv, // pl
        "Надмірне збільшення"sv, // uk
        "Aşırı büyütme"sv, // tr
        "تكبير مفرط"sv, // ar
        "Υπερμεγέθυνση"sv, // el
        "过度放大"sv, // zh
        "بزرگنمایی بیش از حد"sv, // fa
        "Прекомерно увећање"sv, // sr
        "Nadměrné zvětšení"sv, // cs
        "Mărire excesivă"sv, // ro
        "Túlnagyítás"sv, // hu
    },
    {
        "Own vessel"sv, // en
        "Barco propio"sv, // es
        "Mon bateau"sv, // fr
        "Своё судно"sv, // ru
        "Eigenes Schiff"sv, // de
        "Embarcação própria"sv, // pt
        "Propria imbarcazione"sv, // it
        "Eigen schip"sv, // nl
        "Eget fartøy"sv, // nb
        "Eget fartyg"sv, // sv
        "Oma alus"sv, // fi
        "自船"sv, // ja
        "자선"sv, // ko
        "Własny statek"sv, // pl
        "Власне судно"sv, // uk
        "Kendi gemim"sv, // tr
        "سفينتي"sv, // ar
        "Δικό μου σκάφος"sv, // el
        "本船"sv, // zh
        "شناور خودی"sv, // fa
        "Сопствено пловило"sv, // sr
        "Vlastní plavidlo"sv, // cs
        "Nava proprie"sv, // ro
        "Saját hajó"sv, // hu
    },
    {
        "Ownship"sv, // en
        "Mi barco"sv, // es
        "Mon navire"sv, // fr
        "Своё судно"sv, // ru
        "Eigenes Schiff"sv, // de
        "Meu barco"sv, // pt
        "Mia barca"sv, // it
        "Eigen schip"sv, // nl
        "Eget fartøy"sv, // nb
        "Eget fartyg"sv, // sv
        "Oma alus"sv, // fi
        "自船"sv, // ja
        "본선"sv, // ko
        "Własny statek"sv, // pl
        "Власне судно"sv, // uk
        "Kendi teknem"sv, // tr
        "سفينتي"sv, // ar
        "Σκάφος μου"sv, // el
        "本船"sv, // zh
        "شناور من"sv, // fa
        "Мој брод"sv, // sr
        "Moje loď"sv, // cs
        "Nava mea"sv, // ro
        "Saját hajó"sv, // hu
    },
    {
        "Packs only"sv, // en
        "Solo paquetes"sv, // es
        "Packs seuls"sv, // fr
        "Только пакеты"sv, // ru
        "Nur Pakete"sv, // de
        "Só pacotes"sv, // pt
        "Solo pacchetti"sv, // it
        "Alleen pakketten"sv, // nl
        "Kun pakker"sv, // nb
        "Bara paket"sv, // sv
        "Vain paketit"sv, // fi
        "パックのみ"sv, // ja
        "패키지만"sv, // ko
        "Tylko pakiety"sv, // pl
        "Лише пакети"sv, // uk
        "Yalnızca paketler"sv, // tr
        "الحزم فقط"sv, // ar
        "Μόνο πακέτα"sv, // el
        "仅下载包"sv, // zh
        "فقط بسته‌ها"sv, // fa
        "Само пакети"sv, // sr
        "Jen balíčky"sv, // cs
        "Doar pachete"sv, // ro
        "Csak csomagok"sv, // hu
    },
    {
        "Packs only for this session"sv, // en
        "Solo paquetes en esta sesión"sv, // es
        "Packs seuls pour cette session"sv, // fr
        "В этом сеансе только пакеты"sv, // ru
        "Nur Pakete in dieser Sitzung"sv, // de
        "Só pacotes nesta sessão"sv, // pt
        "Solo pacchetti per la sessione"sv, // it
        "Deze sessie alleen pakketten"sv, // nl
        "Kun pakker i økten"sv, // nb
        "Bara paket denna gång"sv, // sv
        "Vain paketit tässä istunnossa"sv, // fi
        "今回はパックのみ"sv, // ja
        "이번 세션은 패키지만"sv, // ko
        "Tylko pakiety w tej sesji"sv, // pl
        "У цьому сеансі лише пакети"sv, // uk
        "Bu oturumda yalnızca paketler"sv, // tr
        "الحزم فقط لهذه الجلسة"sv, // ar
        "Μόνο πακέτα για αυτή τη συνεδρία"sv, // el
        "本次仅下载包"sv, // zh
        "فقط بسته‌ها در این نشست"sv, // fa
        "Само пакети у овој сесији"sv, // sr
        "Nyní jen balíčky"sv, // cs
        "Doar pachete în această sesiune"sv, // ro
        "Most csak csomagok"sv, // hu
    },
    {
        "Pan the chart to place an object under the center cursor"sv, // en
        "Desplace la carta para centrar un objeto bajo el cursor"sv, // es
        "Déplacer la carte pour placer un objet sous le curseur central"sv, // fr
        "Переместите карту так, чтобы объект оказался под курсором в центре"sv, // ru
        "Karte verschieben, bis das Objekt unter dem mittleren Cursor liegt"sv, // de
        "Mova a carta para colocar um objeto sob o cursor central"sv, // pt
        "Spostare la carta per posizionare un oggetto sotto il cursore centrale"sv, // it
        "Verschuif de kaart tot het object onder de middelste cursor ligt"sv, // nl
        "Flytt kartet for å plassere et objekt under midtmarkøren"sv, // nb
        "Flytta sjökortet så att ett objekt hamnar under mittmarkören"sv, // sv
        "Siirrä karttaa niin, että kohde on keskikohdistimen alla"sv, // fi
        "海図を動かして対象を中央カーソルに合わせてください"sv, // ja
        "해도를 움직여 객체를 중앙 커서에 맞추세요"sv, // ko
        "Przesuń mapę, aby umieścić obiekt pod środkowym kursorem"sv, // pl
        "Перемістіть карту, щоб об’єкт опинився під центральним курсором"sv, // uk
        "Nesneyi merkez imlecinin altına getirmek için haritayı kaydırın"sv, // tr
        "حرك الخريطة لوضع عنصر تحت المؤشر المركزي"sv, // ar
        "Μετακινήστε τον χάρτη ώστε το στοιχείο να βρεθεί κάτω από τον κεντρικό δείκτη"sv, // el
        "移动海图，将对象置于中心光标下"sv, // zh
        "نقشه را حرکت دهید تا شیء زیر نشانگر مرکزی قرار گیرد"sv, // fa
        "Померите карту да објекат буде испод средишњег курсора"sv, // sr
        "Posuňte mapu tak, aby byl objekt pod středovým kurzorem"sv, // cs
        "Deplasați harta pentru a plasa un obiect sub cursorul central"sv, // ro
        "Mozgassa a térképet, hogy az elem a középső kurzor alá kerüljön"sv, // hu
    },
    {
        "Pass"sv, // en
        "Pasar"sv, // es
        "Passer"sv, // fr
        "Пройти"sv, // ru
        "Passieren"sv, // de
        "Passar"sv, // pt
        "Passa"sv, // it
        "Passeren"sv, // nl
        "Passer"sv, // nb
        "Passera"sv, // sv
        "Ohita"sv, // fi
        "通過"sv, // ja
        "통과"sv, // ko
        "Miń"sv, // pl
        "Пройти"sv, // uk
        "Geç"sv, // tr
        "عبور"sv, // ar
        "Διέλευση"sv, // el
        "通过"sv, // zh
        "عبور"sv, // fa
        "Прођи"sv, // sr
        "Proplout"sv, // cs
        "Treci"sv, // ro
        "Áthaladás"sv, // hu
    },
    {
        "Pause"sv, // en
        "Pausa"sv, // es
        "Pause"sv, // fr
        "Пауза"sv, // ru
        "Pause"sv, // de
        "Pausa"sv, // pt
        "Pausa"sv, // it
        "Pauze"sv, // nl
        "Pause"sv, // nb
        "Pausa"sv, // sv
        "Tauko"sv, // fi
        "一時停止"sv, // ja
        "일시 정지"sv, // ko
        "Pauza"sv, // pl
        "Пауза"sv, // uk
        "Duraklat"sv, // tr
        "إيقاف مؤقت"sv, // ar
        "Παύση"sv, // el
        "暂停"sv, // zh
        "مکث"sv, // fa
        "Пауза"sv, // sr
        "Pauza"sv, // cs
        "Pauză"sv, // ro
        "Szünet"sv, // hu
    },
    {
        "Paused"sv, // en
        "En pausa"sv, // es
        "En pause"sv, // fr
        "Пауза"sv, // ru
        "Pausiert"sv, // de
        "Em pausa"sv, // pt
        "In pausa"sv, // it
        "Gepauzeerd"sv, // nl
        "På pause"sv, // nb
        "Pausat"sv, // sv
        "Tauolla"sv, // fi
        "一時停止中"sv, // ja
        "일시 중지됨"sv, // ko
        "Wstrzymano"sv, // pl
        "Призупинено"sv, // uk
        "Duraklatıldı"sv, // tr
        "متوقف مؤقتًا"sv, // ar
        "Σε παύση"sv, // el
        "已暂停"sv, // zh
        "متوقف موقت"sv, // fa
        "Паузирано"sv, // sr
        "Pozastaveno"sv, // cs
        "În pauză"sv, // ro
        "Szünetel"sv, // hu
    },
    {
        "Peak temporary space"sv, // en
        "Espacio temporal máximo"sv, // es
        "Espace temporaire maximal"sv, // fr
        "Временное место на диске"sv, // ru
        "Maximaler Zwischenbedarf"sv, // de
        "Espaço temporário máximo"sv, // pt
        "Spazio temporaneo massimo"sv, // it
        "Maximale tijdelijke ruimte"sv, // nl
        "Maks midlertidig plass"sv, // nb
        "Maximalt tillfälligt utrymme"sv, // sv
        "Tilapäistilan enimmäistarve"sv, // fi
        "一時領域の最大容量"sv, // ja
        "최대 임시 공간"sv, // ko
        "Maks. miejsce tymczasowe"sv, // pl
        "Максимум тимчасового місця"sv, // uk
        "En fazla geçici alan"sv, // tr
        "أقصى مساحة مؤقتة"sv, // ar
        "Μέγιστος προσωρινός χώρος"sv, // el
        "最大临时空间"sv, // zh
        "حداکثر فضای موقت"sv, // fa
        "Највише привременог простора"sv, // sr
        "Maximální dočasné místo"sv, // cs
        "Spațiu temporar maxim"sv, // ro
        "Maximális ideiglenes tárhely"sv, // hu
    },
    {
        "Peru raster"sv, // en
        "Perú ráster"sv, // es
        "Pérou raster"sv, // fr
        "Перу, растр"sv, // ru
        "Peru Raster"sv, // de
        "Peru raster"sv, // pt
        "Perù raster"sv, // it
        "Peru raster"sv, // nl
        "Peru raster"sv, // nb
        "Peru raster"sv, // sv
        "Peru rasteri"sv, // fi
        "ペルーラスター"sv, // ja
        "페루 래스터"sv, // ko
        "Peru raster"sv, // pl
        "Перу растр"sv, // uk
        "Peru raster"sv, // tr
        "بيرو النقطية"sv, // ar
        "Περού ράστερ"sv, // el
        "秘鲁栅格"sv, // zh
        "پرو شطرنجی"sv, // fa
        "Перу растер"sv, // sr
        "Peru rastr"sv, // cs
        "Peru raster"sv, // ro
        "Peru raszter"sv, // hu
    },
    {
        "Pick another chart or Reset"sv, // en
        "Elija otra carta o reinicie"sv, // es
        "Choisir une autre carte ou réinitialiser"sv, // fr
        "Выберите другую карту или нажмите «Сброс»"sv, // ru
        "Andere Karte wählen oder zurücksetzen"sv, // de
        "Escolha outra carta ou reponha"sv, // pt
        "Scegliere un’altra carta o azzerare"sv, // it
        "Kies een andere kaart of herstel"sv, // nl
        "Velg et annet kart eller nullstill"sv, // nb
        "Välj ett annat kort eller återställ"sv, // sv
        "Valitse toinen kartta tai palauta"sv, // fi
        "別の海図を選ぶかリセットしてください"sv, // ja
        "다른 해도를 선택하거나 초기화하세요"sv, // ko
        "Wybierz inną mapę lub zresetuj"sv, // pl
        "Виберіть іншу карту або скиньте"sv, // uk
        "Başka harita seçin veya sıfırlayın"sv, // tr
        "اختر خريطة أخرى أو أعد الضبط"sv, // ar
        "Επιλέξτε άλλο χάρτη ή κάντε επαναφορά"sv, // el
        "请选择其他海图或重置"sv, // zh
        "نقشه دیگری انتخاب یا بازنشانی کنید"sv, // fa
        "Изаберите другу карту или ресетујте"sv, // sr
        "Vyberte jinou mapu nebo obnovte výběr"sv, // cs
        "Alegeți altă hartă sau resetați"sv, // ro
        "Válasszon másik térképet vagy állítsa vissza"sv, // hu
    },
    {
        "Pin"sv, // en
        "Fijar"sv, // es
        "Fixer"sv, // fr
        "Закрепить"sv, // ru
        "Fixieren"sv, // de
        "Fixar"sv, // pt
        "Fissa"sv, // it
        "Vastzetten"sv, // nl
        "Fest"sv, // nb
        "Fäst"sv, // sv
        "Kiinnitä"sv, // fi
        "固定"sv, // ja
        "고정"sv, // ko
        "Przypnij"sv, // pl
        "Закріпити"sv, // uk
        "Sabitle"sv, // tr
        "تثبيت"sv, // ar
        "Στερέωση"sv, // el
        "固定"sv, // zh
        "سنجاق"sv, // fa
        "Закачи"sv, // sr
        "Připnout"sv, // cs
        "Fixează"sv, // ro
        "Rögzítés"sv, // hu
    },
    {
        "Pinned"sv, // en
        "Fijado"sv, // es
        "Fixé"sv, // fr
        "Закреплено"sv, // ru
        "Fixiert"sv, // de
        "Fixo"sv, // pt
        "Fisso"sv, // it
        "Vast"sv, // nl
        "Festet"sv, // nb
        "Fäst"sv, // sv
        "Kiinnitetty"sv, // fi
        "固定済み"sv, // ja
        "고정됨"sv, // ko
        "Przypięty"sv, // pl
        "Закріплено"sv, // uk
        "Sabit"sv, // tr
        "مثبت"sv, // ar
        "Σταθερό"sv, // el
        "已固定"sv, // zh
        "ثابت"sv, // fa
        "Закачено"sv, // sr
        "Připnuto"sv, // cs
        "Fixat"sv, // ro
        "Rögzített"sv, // hu
    },
    {
        "Plan"sv, // en
        "Plan"sv, // es
        "Plan"sv, // fr
        "План"sv, // ru
        "Plan"sv, // de
        "Plano"sv, // pt
        "Piano"sv, // it
        "Plan"sv, // nl
        "Plan"sv, // nb
        "Plan"sv, // sv
        "Suunnitelma"sv, // fi
        "予定"sv, // ja
        "계획"sv, // ko
        "Plan"sv, // pl
        "План"sv, // uk
        "Plan"sv, // tr
        "الخطة"sv, // ar
        "Σχέδιο"sv, // el
        "计划"sv, // zh
        "برنامه"sv, // fa
        "План"sv, // sr
        "Plán"sv, // cs
        "Plan"sv, // ro
        "Terv"sv, // hu
    },
    {
        "Points"sv, // en
        "Puntos"sv, // es
        "Points"sv, // fr
        "Точки"sv, // ru
        "Punkte"sv, // de
        "Pontos"sv, // pt
        "Punti"sv, // it
        "Punten"sv, // nl
        "Punkter"sv, // nb
        "Punkter"sv, // sv
        "Pisteet"sv, // fi
        "地点"sv, // ja
        "지점"sv, // ko
        "Punkty"sv, // pl
        "Точки"sv, // uk
        "Noktalar"sv, // tr
        "نقاط"sv, // ar
        "Σημεία"sv, // el
        "航点"sv, // zh
        "نقاط"sv, // fa
        "Тачке"sv, // sr
        "Body"sv, // cs
        "Puncte"sv, // ro
        "Pontok"sv, // hu
    },
    {
        "Port"sv, // en
        "Babor"sv, // es
        "Bâbord"sv, // fr
        "Левый борт"sv, // ru
        "Backbord"sv, // de
        "Bombordo"sv, // pt
        "Sinistra"sv, // it
        "Bakboord"sv, // nl
        "Babord"sv, // nb
        "Babord"sv, // sv
        "Paapuuri"sv, // fi
        "左舷"sv, // ja
        "좌현"sv, // ko
        "Lewa burta"sv, // pl
        "Лівий борт"sv, // uk
        "İskele"sv, // tr
        "الميسرة"sv, // ar
        "Αριστερά"sv, // el
        "左舷"sv, // zh
        "سمت چپ"sv, // fa
        "Леви бок"sv, // sr
        "Levobok"sv, // cs
        "Babord"sv, // ro
        "Bal oldal"sv, // hu
    },
    {
        "Position unavailable"sv, // en
        "Posición no disponible"sv, // es
        "Position indisponible"sv, // fr
        "Позиция недоступна"sv, // ru
        "Position nicht verfügbar"sv, // de
        "Posição indisponível"sv, // pt
        "Posizione non disponibile"sv, // it
        "Positie niet beschikbaar"sv, // nl
        "Posisjon utilgjengelig"sv, // nb
        "Position saknas"sv, // sv
        "Sijainti puuttuu"sv, // fi
        "位置情報なし"sv, // ja
        "위치 사용 불가"sv, // ko
        "Pozycja niedostępna"sv, // pl
        "Позиція недоступна"sv, // uk
        "Konum yok"sv, // tr
        "الموقع غير متاح"sv, // ar
        "Θέση μη διαθέσιμη"sv, // el
        "位置不可用"sv, // zh
        "موقعیت در دسترس نیست"sv, // fa
        "Положај недоступан"sv, // sr
        "Poloha nedostupná"sv, // cs
        "Poziție indisponibilă"sv, // ro
        "Pozíció nem érhető el"sv, // hu
    },
    {
        "Position unknown"sv, // en
        "Posición desconocida"sv, // es
        "Position inconnue"sv, // fr
        "Позиция неизвестна"sv, // ru
        "Position unbekannt"sv, // de
        "Posição desconhecida"sv, // pt
        "Posizione ignota"sv, // it
        "Positie onbekend"sv, // nl
        "Ukjent posisjon"sv, // nb
        "Okänd position"sv, // sv
        "Sijainti tuntematon"sv, // fi
        "位置不明"sv, // ja
        "위치 모름"sv, // ko
        "Nieznana pozycja"sv, // pl
        "Позиція невідома"sv, // uk
        "Konum bilinmiyor"sv, // tr
        "الموقع مجهول"sv, // ar
        "Άγνωστη θέση"sv, // el
        "位置未知"sv, // zh
        "موقعیت نامعلوم"sv, // fa
        "Непознат положај"sv, // sr
        "Poloha neznámá"sv, // cs
        "Poziție necunoscută"sv, // ro
        "Ismeretlen hely"sv, // hu
    },
    {
        "Prediction"sv, // en
        "Predicción"sv, // es
        "Prévision"sv, // fr
        "Прогноз"sv, // ru
        "Vorhersage"sv, // de
        "Previsão"sv, // pt
        "Previsione"sv, // it
        "Voorspelling"sv, // nl
        "Prognose"sv, // nb
        "Prognos"sv, // sv
        "Ennuste"sv, // fi
        "予測"sv, // ja
        "예측"sv, // ko
        "Prognoza"sv, // pl
        "Прогноз"sv, // uk
        "Tahmin"sv, // tr
        "التنبؤ"sv, // ar
        "Πρόβλεψη"sv, // el
        "预报"sv, // zh
        "پیش‌بینی"sv, // fa
        "Прогноза"sv, // sr
        "Předpověď"sv, // cs
        "Predicție"sv, // ro
        "Előrejelzés"sv, // hu
    },
    {
        "Preparing chart symbols"sv, // en
        "Preparando símbolos"sv, // es
        "Préparation des symboles"sv, // fr
        "Подготовка знаков"sv, // ru
        "Symbole vorbereiten"sv, // de
        "A preparar símbolos"sv, // pt
        "Preparazione simboli"sv, // it
        "Symbolen voorbereiden"sv, // nl
        "Klargjør symboler"sv, // nb
        "Förbereder symboler"sv, // sv
        "Valmistellaan symboleja"sv, // fi
        "海図記号を準備中"sv, // ja
        "해도 기호 준비 중"sv, // ko
        "Przygotowanie symboli"sv, // pl
        "Підготовка символів"sv, // uk
        "Simgeler hazırlanıyor"sv, // tr
        "تجهيز رموز الخرائط"sv, // ar
        "Προετοιμασία συμβόλων"sv, // el
        "正在准备海图符号"sv, // zh
        "آماده‌سازی نمادها"sv, // fa
        "Припрема симбола"sv, // sr
        "Příprava symbolů"sv, // cs
        "Pregătire simboluri"sv, // ro
        "Jelek előkészítése"sv, // hu
    },
    {
        "Preparing charts"sv, // en
        "Preparando cartas"sv, // es
        "Préparation des cartes"sv, // fr
        "Подготовка карт"sv, // ru
        "Karten vorbereiten"sv, // de
        "A preparar cartas"sv, // pt
        "Preparazione carte"sv, // it
        "Kaarten voorbereiden"sv, // nl
        "Klargjør kart"sv, // nb
        "Förbereder kartor"sv, // sv
        "Valmistellaan karttoja"sv, // fi
        "海図の準備中"sv, // ja
        "해도 준비 중"sv, // ko
        "Przygotowanie map"sv, // pl
        "Підготовка карт"sv, // uk
        "Haritalar hazırlanıyor"sv, // tr
        "تجهيز الخرائط"sv, // ar
        "Προετοιμασία χαρτών"sv, // el
        "正在准备海图"sv, // zh
        "آماده‌سازی نقشه‌ها"sv, // fa
        "Припрема карата"sv, // sr
        "Příprava map"sv, // cs
        "Pregătire hărți"sv, // ro
        "Térképek előkészítése"sv, // hu
    },
    {
        "Preparing charts in the background"sv, // en
        "Preparando cartas en segundo plano"sv, // es
        "Préparation des cartes en arrière-plan"sv, // fr
        "Фоновая подготовка карт"sv, // ru
        "Karten werden im Hintergrund vorbereitet"sv, // de
        "Preparando cartas em segundo plano"sv, // pt
        "Preparazione carte in background"sv, // it
        "Kaarten op de achtergrond voorbereiden"sv, // nl
        "Forbereder kart i bakgrunnen"sv, // nb
        "Förbereder sjökort i bakgrunden"sv, // sv
        "Valmistellaan karttoja taustalla"sv, // fi
        "バックグラウンドで海図を準備中"sv, // ja
        "백그라운드에서 해도 준비 중"sv, // ko
        "Przygotowanie map w tle"sv, // pl
        "Фонова підготовка карт"sv, // uk
        "Haritalar arka planda hazırlanıyor"sv, // tr
        "إعداد الخرائط في الخلفية"sv, // ar
        "Προετοιμασία χαρτών στο παρασκήνιο"sv, // el
        "正在后台准备海图"sv, // zh
        "آماده‌سازی نقشه در پس‌زمینه"sv, // fa
        "Припрема карата у позадини"sv, // sr
        "Příprava map na pozadí"sv, // cs
        "Pregătire hărți în fundal"sv, // ro
        "Térképek előkészítése a háttérben"sv, // hu
    },
    {
        "Providers"sv, // en
        "Proveedores"sv, // es
        "Fournisseurs"sv, // fr
        "Источники"sv, // ru
        "Anbieter"sv, // de
        "Provedores"sv, // pt
        "Fornitori"sv, // it
        "Aanbieders"sv, // nl
        "Tilbydere"sv, // nb
        "Leverantörer"sv, // sv
        "Tarjoajat"sv, // fi
        "提供元"sv, // ja
        "제공자"sv, // ko
        "Dostawcy"sv, // pl
        "Джерела"sv, // uk
        "Sağlayıcılar"sv, // tr
        "المزودون"sv, // ar
        "Πάροχοι"sv, // el
        "提供方"sv, // zh
        "ارائه‌دهندگان"sv, // fa
        "Извори"sv, // sr
        "Poskytovatelé"sv, // cs
        "Furnizori"sv, // ro
        "Szolgáltatók"sv, // hu
    },
    {
        "Published"sv, // en
        "Publicado"sv, // es
        "Publié"sv, // fr
        "Дата выпуска"sv, // ru
        "Veröffentlicht"sv, // de
        "Publicação"sv, // pt
        "Pubblicazione"sv, // it
        "Gepubliceerd"sv, // nl
        "Publisert"sv, // nb
        "Publicerat"sv, // sv
        "Julkaistu"sv, // fi
        "公開日"sv, // ja
        "발행일"sv, // ko
        "Opublikowano"sv, // pl
        "Опубліковано"sv, // uk
        "Yayın tarihi"sv, // tr
        "تاريخ النشر"sv, // ar
        "Δημοσίευση"sv, // el
        "发布日期"sv, // zh
        "تاریخ انتشار"sv, // fa
        "Објављено"sv, // sr
        "Vydáno"sv, // cs
        "Publicare"sv, // ro
        "Kiadás"sv, // hu
    },
    {
        "Queued"sv, // en
        "En cola"sv, // es
        "En attente"sv, // fr
        "В очереди"sv, // ru
        "In der Warteschlange"sv, // de
        "Na fila"sv, // pt
        "In coda"sv, // it
        "In de wachtrij"sv, // nl
        "I kø"sv, // nb
        "I kö"sv, // sv
        "Jonossa"sv, // fi
        "順番待ち"sv, // ja
        "대기 중"sv, // ko
        "W kolejce"sv, // pl
        "У черзі"sv, // uk
        "Sırada"sv, // tr
        "في قائمة الانتظار"sv, // ar
        "Σε αναμονή"sv, // el
        "排队中"sv, // zh
        "در صف"sv, // fa
        "На чекању"sv, // sr
        "Ve frontě"sv, // cs
        "În coadă"sv, // ro
        "Sorban áll"sv, // hu
    },
    {
        "Quilt"sv, // en
        "Mosaico"sv, // es
        "Mosaïque"sv, // fr
        "Мозаика"sv, // ru
        "Mosaik"sv, // de
        "Mosaico"sv, // pt
        "Mosaico"sv, // it
        "Mozaïek"sv, // nl
        "Mosaikk"sv, // nb
        "Mosaik"sv, // sv
        "Mosaiikki"sv, // fi
        "合成"sv, // ja
        "모자이크"sv, // ko
        "Mozaika"sv, // pl
        "Мозаїка"sv, // uk
        "Mozaik"sv, // tr
        "فسيفساء"sv, // ar
        "Μωσαϊκό"sv, // el
        "拼接"sv, // zh
        "ترکیب"sv, // fa
        "Мозаик"sv, // sr
        "Mozaika"sv, // cs
        "Mozaic"sv, // ro
        "Mozaik"sv, // hu
    },
    {
        "Radius"sv, // en
        "Radio"sv, // es
        "Rayon"sv, // fr
        "Радиус"sv, // ru
        "Radius"sv, // de
        "Raio"sv, // pt
        "Raggio"sv, // it
        "Straal"sv, // nl
        "Radius"sv, // nb
        "Radie"sv, // sv
        "Säde"sv, // fi
        "半径"sv, // ja
        "반경"sv, // ko
        "Promień"sv, // pl
        "Радіус"sv, // uk
        "Yarıçap"sv, // tr
        "نصف القطر"sv, // ar
        "Ακτίνα"sv, // el
        "半径"sv, // zh
        "شعاع"sv, // fa
        "Полупречник"sv, // sr
        "Poloměr"sv, // cs
        "Rază"sv, // ro
        "Sugár"sv, // hu
    },
    {
        "Raster"sv, // en
        "Ráster"sv, // es
        "Raster"sv, // fr
        "Растр"sv, // ru
        "Raster"sv, // de
        "Raster"sv, // pt
        "Raster"sv, // it
        "Raster"sv, // nl
        "Raster"sv, // nb
        "Raster"sv, // sv
        "Rasteri"sv, // fi
        "ラスター"sv, // ja
        "래스터"sv, // ko
        "Raster"sv, // pl
        "Растр"sv, // uk
        "Raster"sv, // tr
        "نقطي"sv, // ar
        "Ψηφιδωτό"sv, // el
        "栅格"sv, // zh
        "رستری"sv, // fa
        "Растер"sv, // sr
        "Rastr"sv, // cs
        "Raster"sv, // ro
        "Raszter"sv, // hu
    },
    {
        "Raster charts"sv, // en
        "Cartas ráster"sv, // es
        "Cartes raster"sv, // fr
        "Растровые карты"sv, // ru
        "Rasterkarten"sv, // de
        "Cartas raster"sv, // pt
        "Carte raster"sv, // it
        "Rasterkaarten"sv, // nl
        "Rasterkart"sv, // nb
        "Rastersjökort"sv, // sv
        "Rasterikartat"sv, // fi
        "ラスター海図"sv, // ja
        "래스터 해도"sv, // ko
        "Mapy rastrowe"sv, // pl
        "Растрові карти"sv, // uk
        "Raster haritalar"sv, // tr
        "خرائط نقطية"sv, // ar
        "Ψηφιδωτοί χάρτες"sv, // el
        "栅格海图"sv, // zh
        "نقشه‌های شطرنجی"sv, // fa
        "Растерске карте"sv, // sr
        "Rastrové mapy"sv, // cs
        "Hărți raster"sv, // ro
        "Raszteres térképek"sv, // hu
    },
    {
        "Read NOAA terms"sv, // en
        "Leer las condiciones de NOAA"sv, // es
        "Lire les conditions NOAA"sv, // fr
        "Условия NOAA"sv, // ru
        "NOAA-Bedingungen lesen"sv, // de
        "Ler termos da NOAA"sv, // pt
        "Leggi le condizioni NOAA"sv, // it
        "NOAA-voorwaarden lezen"sv, // nl
        "Les NOAA-vilkår"sv, // nb
        "Läs NOAA:s villkor"sv, // sv
        "Lue NOAA:n ehdot"sv, // fi
        "NOAAの規約を読む"sv, // ja
        "NOAA 약관 읽기"sv, // ko
        "Czytaj warunki NOAA"sv, // pl
        "Умови NOAA"sv, // uk
        "NOAA koşullarını oku"sv, // tr
        "اقرأ شروط NOAA"sv, // ar
        "Διαβάστε τους όρους NOAA"sv, // el
        "阅读 NOAA 条款"sv, // zh
        "مطالعه شرایط NOAA"sv, // fa
        "Прочитајте услове NOAA"sv, // sr
        "Přečíst podmínky NOAA"sv, // cs
        "Citește condițiile NOAA"sv, // ro
        "NOAA feltételek"sv, // hu
    },
    {
        "Ready to install"sv, // en
        "Listo para instalar"sv, // es
        "Prêt à installer"sv, // fr
        "Готово к установке"sv, // ru
        "Bereit zur Installation"sv, // de
        "Pronto a instalar"sv, // pt
        "Pronto per l’installazione"sv, // it
        "Klaar voor installatie"sv, // nl
        "Klar til installasjon"sv, // nb
        "Klar att installera"sv, // sv
        "Valmis asennettavaksi"sv, // fi
        "インストール準備完了"sv, // ja
        "설치 준비 완료"sv, // ko
        "Gotowe do instalacji"sv, // pl
        "Готово до встановлення"sv, // uk
        "Kuruluma hazır"sv, // tr
        "جاهز للتثبيت"sv, // ar
        "Έτοιμο για εγκατάσταση"sv, // el
        "可以安装"sv, // zh
        "آماده نصب"sv, // fa
        "Спремно за инсталацију"sv, // sr
        "Připraveno k instalaci"sv, // cs
        "Gata de instalare"sv, // ro
        "Telepítésre kész"sv, // hu
    },
    {
        "Recheck passage"sv, // en
        "Revisar ruta"sv, // es
        "Revérifier"sv, // fr
        "Перепроверить"sv, // ru
        "Erneut prüfen"sv, // de
        "Rever rota"sv, // pt
        "Riverifica"sv, // it
        "Hertoets"sv, // nl
        "Sjekk igjen"sv, // nb
        "Kontrollera igen"sv, // sv
        "Tarkista reitti"sv, // fi
        "再確認"sv, // ja
        "재확인"sv, // ko
        "Sprawdź trasę"sv, // pl
        "Перевірити знову"sv, // uk
        "Tekrar denetle"sv, // tr
        "تحقق مجددا"sv, // ar
        "Επανέλεγχος"sv, // el
        "重新检查"sv, // zh
        "بررسی مجدد"sv, // fa
        "Провери опет"sv, // sr
        "Ověřit znovu"sv, // cs
        "Reverifică"sv, // ro
        "Újraellenőrzés"sv, // hu
    },
    {
        "Reconnect and check storage"sv, // en
        "Reconectar y comprobar el disco"sv, // es
        "Reconnecter et vérifier le disque"sv, // fr
        "Подключить и проверить диск"sv, // ru
        "Speicher erneut prüfen"sv, // de
        "Reconectar e verificar o disco"sv, // pt
        "Ricollega e verifica il disco"sv, // it
        "Schijf opnieuw aansluiten en controleren"sv, // nl
        "Koble til og sjekk disken"sv, // nb
        "Anslut och kontrollera disken"sv, // sv
        "Liitä ja tarkista asema"sv, // fi
        "再接続して保存先を確認"sv, // ja
        "다시 연결하여 저장소 확인"sv, // ko
        "Podłącz i sprawdź dysk"sv, // pl
        "Під’єднати й перевірити диск"sv, // uk
        "Yeniden bağla ve diski denetle"sv, // tr
        "أعد التوصيل وافحص القرص"sv, // ar
        "Επανασύνδεση και έλεγχος δίσκου"sv, // el
        "重新连接并检查存储设备"sv, // zh
        "اتصال دوباره و بررسی دیسک"sv, // fa
        "Повежи и провери диск"sv, // sr
        "Připojit a zkontrolovat disk"sv, // cs
        "Reconectează și verifică discul"sv, // ro
        "Újracsatlakozás és ellenőrzés"sv, // hu
    },
    {
        "Reconnect storage or choose a folder"sv, // en
        "Conecta el disco o elige otra carpeta"sv, // es
        "Reconnectez le disque ou choisissez un dossier"sv, // fr
        "Подключите диск или выберите папку"sv, // ru
        "Speicher verbinden oder Ordner wählen"sv, // de
        "Reconecte o disco ou escolha uma pasta"sv, // pt
        "Ricollega il disco o scegli una cartella"sv, // it
        "Sluit de schijf weer aan of kies een map"sv, // nl
        "Koble til disken igjen eller velg mappe"sv, // nb
        "Anslut disken igen eller välj mapp"sv, // sv
        "Liitä asema uudelleen tai valitse kansio"sv, // fi
        "ドライブを再接続するかフォルダーを選択"sv, // ja
        "저장소를 다시 연결하거나 폴더 선택"sv, // ko
        "Podłącz dysk ponownie lub wybierz folder"sv, // pl
        "Під’єднайте диск або виберіть теку"sv, // uk
        "Diski yeniden bağlayın veya klasör seçin"sv, // tr
        "أعد توصيل القرص أو اختر مجلدًا"sv, // ar
        "Συνδέστε ξανά τον δίσκο ή επιλέξτε φάκελο"sv, // el
        "重新连接存储设备或选择文件夹"sv, // zh
        "دیسک را دوباره وصل یا پوشه‌ای انتخاب کنید"sv, // fa
        "Поново повежите диск или изаберите фасциклу"sv, // sr
        "Připojte znovu disk nebo vyberte složku"sv, // cs
        "Reconectați discul sau alegeți un dosar"sv, // ro
        "Csatlakoztassa újra a meghajtót vagy válasszon mappát"sv, // hu
    },
    {
        "Redo"sv, // en
        "Rehacer"sv, // es
        "Rétablir"sv, // fr
        "Повторить"sv, // ru
        "Wiederholen"sv, // de
        "Refazer"sv, // pt
        "Ripeti"sv, // it
        "Opnieuw"sv, // nl
        "Gjør om"sv, // nb
        "Gör om"sv, // sv
        "Tee uudelleen"sv, // fi
        "やり直す"sv, // ja
        "다시 실행"sv, // ko
        "Ponów"sv, // pl
        "Повторити"sv, // uk
        "Yinele"sv, // tr
        "إعادة"sv, // ar
        "Επανάληψη"sv, // el
        "重做"sv, // zh
        "بازانجام"sv, // fa
        "Понови"sv, // sr
        "Znovu"sv, // cs
        "Refă"sv, // ro
        "Újra"sv, // hu
    },
    {
        "Reduced"sv, // en
        "Reducido"sv, // es
        "Réduit"sv, // fr
        "Сокращённая"sv, // ru
        "Reduziert"sv, // de
        "Reduzido"sv, // pt
        "Ridotto"sv, // it
        "Beperkt"sv, // nl
        "Redusert"sv, // nb
        "Reducerad"sv, // sv
        "Suppea"sv, // fi
        "簡略"sv, // ja
        "간략"sv, // ko
        "Ograniczona"sv, // pl
        "Скорочена"sv, // uk
        "Azaltılmış"sv, // tr
        "مختصرة"sv, // ar
        "Μειωμένη"sv, // el
        "精简"sv, // zh
        "کاهش‌یافته"sv, // fa
        "Смањена"sv, // sr
        "Omezená"sv, // cs
        "Redus"sv, // ro
        "Csökkentett"sv, // hu
    },
    {
        "Reference"sv, // en
        "Referencia"sv, // es
        "Référence"sv, // fr
        "Опорная карта"sv, // ru
        "Referenz"sv, // de
        "Referência"sv, // pt
        "Riferimento"sv, // it
        "Referentie"sv, // nl
        "Referanse"sv, // nb
        "Referens"sv, // sv
        "Viite"sv, // fi
        "基準"sv, // ja
        "기준"sv, // ko
        "Odniesienie"sv, // pl
        "Опорна карта"sv, // uk
        "Referans"sv, // tr
        "المرجع"sv, // ar
        "Αναφορά"sv, // el
        "参考"sv, // zh
        "مرجع"sv, // fa
        "Референца"sv, // sr
        "Reference"sv, // cs
        "Referință"sv, // ro
        "Hivatkozás"sv, // hu
    },
    {
        "Refresh conditions before rerouting"sv, // en
        "Actualice las condiciones antes de recalcular"sv, // es
        "Actualisez les conditions avant de recalculer"sv, // fr
        "Обновите условия перед перерасчётом"sv, // ru
        "Vor Neuberechnung Bedingungen aktualisieren"sv, // de
        "Atualize as condições antes de recalcular"sv, // pt
        "Aggiorna le condizioni prima di ricalcolare"sv, // it
        "Ververs de gegevens vóór herberekening"sv, // nl
        "Oppdater forholdene før ny rute"sv, // nb
        "Uppdatera villkoren före omräkning"sv, // sv
        "Päivitä olosuhteet ennen uutta reititystä"sv, // fi
        "再計算前に条件を更新"sv, // ja
        "재탐색 전 조건 갱신"sv, // ko
        "Odśwież warunki przed przeliczeniem"sv, // pl
        "Оновіть умови перед перерахунком"sv, // uk
        "Yeniden hesaplamadan önce koşulları güncelleyin"sv, // tr
        "حدّث الظروف قبل إعادة التوجيه"sv, // ar
        "Ανανέωση συνθηκών πριν τη νέα χάραξη"sv, // el
        "重新规划前请更新条件"sv, // zh
        "پیش از مسیریابی مجدد شرایط را به‌روز کنید"sv, // fa
        "Ажурирајте услове пре прерачунавања"sv, // sr
        "Před přepočtem obnovte podmínky"sv, // cs
        "Actualizați condițiile înainte de recalculare"sv, // ro
        "Újratervezés előtt frissítse a feltételeket"sv, // hu
    },
    {
        "Rejoin"sv, // en
        "Retomar"sv, // es
        "Rejoindre"sv, // fr
        "Вернуться"sv, // ru
        "Zur Route"sv, // de
        "Retomar"sv, // pt
        "Rientra"sv, // it
        "Hervatten"sv, // nl
        "Til rute"sv, // nb
        "Till rutt"sv, // sv
        "Palaa"sv, // fi
        "復帰"sv, // ja
        "복귀"sv, // ko
        "Powrót"sv, // pl
        "Повернутись"sv, // uk
        "Rotaya dön"sv, // tr
        "عودة"sv, // ar
        "Επιστροφή"sv, // el
        "返回航线"sv, // zh
        "بازگشت"sv, // fa
        "Врати се"sv, // sr
        "Návrat"sv, // cs
        "Revino"sv, // ro
        "Visszatérés"sv, // hu
    },
    {
        "Relative to hull"sv, // en
        "Desde el casco"sv, // es
        "Depuis la coque"sv, // fr
        "От корпуса"sv, // ru
        "Vom Rumpf"sv, // de
        "Do casco"sv, // pt
        "Dallo scafo"sv, // it
        "Vanaf de romp"sv, // nl
        "Fra skroget"sv, // nb
        "Från skrovet"sv, // sv
        "Rungosta"sv, // fi
        "船体から"sv, // ja
        "선체 기준"sv, // ko
        "Od kadłuba"sv, // pl
        "Від корпусу"sv, // uk
        "Gövdeden"sv, // tr
        "من الهيكل"sv, // ar
        "Από τη γάστρα"sv, // el
        "相对船体"sv, // zh
        "از بدنه"sv, // fa
        "Од трупа"sv, // sr
        "Od trupu"sv, // cs
        "Față de cocă"sv, // ro
        "Hajótesttől"sv, // hu
    },
    {
        "Relative to midship"sv, // en
        "Desde el centro"sv, // es
        "Depuis le milieu"sv, // fr
        "От миделя"sv, // ru
        "Von der Schiffsmitte"sv, // de
        "De meia-nau"sv, // pt
        "Dal centro"sv, // it
        "Vanaf midscheeps"sv, // nl
        "Fra midtskips"sv, // nb
        "Från midskepps"sv, // sv
        "Keskeltä"sv, // fi
        "中央から"sv, // ja
        "중앙 기준"sv, // ko
        "Od środka"sv, // pl
        "Від міделя"sv, // uk
        "Ortadan"sv, // tr
        "من الوسط"sv, // ar
        "Από το μέσο"sv, // el
        "相对船中"sv, // zh
        "از میانه"sv, // fa
        "Од средине"sv, // sr
        "Od středu"sv, // cs
        "Față de centru"sv, // ro
        "Középtől"sv, // hu
    },
    {
        "Relief"sv, // en
        "Relieve"sv, // es
        "Relief"sv, // fr
        "Рельеф"sv, // ru
        "Relief"sv, // de
        "Relevo"sv, // pt
        "Rilievo"sv, // it
        "Reliëf"sv, // nl
        "Relieff"sv, // nb
        "Relief"sv, // sv
        "Maasto"sv, // fi
        "地形"sv, // ja
        "지형"sv, // ko
        "Rzeźba"sv, // pl
        "Рельєф"sv, // uk
        "Arazi"sv, // tr
        "التضاريس"sv, // ar
        "Ανάγλυφο"sv, // el
        "地形"sv, // zh
        "ناهمواری"sv, // fa
        "Рељеф"sv, // sr
        "Reliéf"sv, // cs
        "Relief"sv, // ro
        "Domborzat"sv, // hu
    },
    {
        "Relief unavailable"sv, // en
        "Relieve no disponible"sv, // es
        "Relief indisponible"sv, // fr
        "Рельеф недоступен"sv, // ru
        "Relief nicht verfügbar"sv, // de
        "Relevo indisponível"sv, // pt
        "Rilievo non disponibile"sv, // it
        "Reliëf niet beschikbaar"sv, // nl
        "Relieff utilgjengelig"sv, // nb
        "Relief saknas"sv, // sv
        "Maastoa ei saatavilla"sv, // fi
        "地形利用不可"sv, // ja
        "지형 사용 불가"sv, // ko
        "Rzeźba niedostępna"sv, // pl
        "Рельєф недоступний"sv, // uk
        "Arazi yok"sv, // tr
        "التضاريس غير متاحة"sv, // ar
        "Μη διαθέσιμο ανάγλυφο"sv, // el
        "地形不可用"sv, // zh
        "ناهمواری در دسترس نیست"sv, // fa
        "Рељеф недоступан"sv, // sr
        "Reliéf nedostupný"sv, // cs
        "Relief indisponibil"sv, // ro
        "Domborzat nem érhető el"sv, // hu
    },
    {
        "Remaining"sv, // en
        "Resta"sv, // es
        "Reste"sv, // fr
        "Осталось"sv, // ru
        "Rest"sv, // de
        "Resta"sv, // pt
        "Restano"sv, // it
        "Rest"sv, // nl
        "Igjen"sv, // nb
        "Kvar"sv, // sv
        "Jäljellä"sv, // fi
        "残り"sv, // ja
        "남음"sv, // ko
        "Pozostało"sv, // pl
        "Залишок"sv, // uk
        "Kalan"sv, // tr
        "المتبقي"sv, // ar
        "Απομένουν"sv, // el
        "剩余"sv, // zh
        "باقی"sv, // fa
        "Преостало"sv, // sr
        "Zbývá"sv, // cs
        "Rămas"sv, // ro
        "Hátra"sv, // hu
    },
    {
        "Remove"sv, // en
        "Eliminar"sv, // es
        "Supprimer"sv, // fr
        "Удалить"sv, // ru
        "Entfernen"sv, // de
        "Remover"sv, // pt
        "Rimuovi"sv, // it
        "Verwijderen"sv, // nl
        "Fjern"sv, // nb
        "Ta bort"sv, // sv
        "Poista"sv, // fi
        "削除"sv, // ja
        "삭제"sv, // ko
        "Usuń"sv, // pl
        "Видалити"sv, // uk
        "Kaldır"sv, // tr
        "إزالة"sv, // ar
        "Αφαίρεση"sv, // el
        "移除"sv, // zh
        "حذف"sv, // fa
        "Уклони"sv, // sr
        "Odebrat"sv, // cs
        "Elimină"sv, // ro
        "Eltávolítás"sv, // hu
    },
    {
        "Remove basemap and reinstall?"sv, // en
        "¿Quitar y reinstalar el mapa mundial?"sv, // es
        "Supprimer et réinstaller le fond mondial ?"sv, // fr
        "Удалить и переустановить карту мира?"sv, // ru
        "Weltkarte neu installieren?"sv, // de
        "Remover e reinstalar o mapa mundial?"sv, // pt
        "Eliminare e reinstallare la carta base?"sv, // it
        "Wereldkaart wissen en opnieuw installeren?"sv, // nl
        "Fjerne og installere verdenskartet på nytt?"sv, // nb
        "Ta bort och installera om världskartan?"sv, // sv
        "Poistetaanko maailmankartta ja asennetaanko se uudelleen?"sv, // fi
        "基本図を削除して再インストールしますか？"sv, // ja
        "기본 지도를 삭제하고 다시 설치할까요?"sv, // ko
        "Usunąć mapę świata i zainstalować ponownie?"sv, // pl
        "Видалити й перевстановити карту світу?"sv, // uk
        "Dünya haritası kaldırılıp yeniden kurulsun mu?"sv, // tr
        "إزالة خريطة العالم وإعادة تثبيتها؟"sv, // ar
        "Αφαίρεση και επανεγκατάσταση του χάρτη;"sv, // el
        "移除并重新安装底图吗？"sv, // zh
        "نقشه جهان حذف و دوباره نصب شود؟"sv, // fa
        "Уклонити и поново инсталирати карту света?"sv, // sr
        "Odebrat a znovu nainstalovat mapu světa?"sv, // cs
        "Eliminați și reinstalați harta lumii?"sv, // ro
        "Eltávolítja és újratelepíti a világtérképet?"sv, // hu
    },
    {
        "Remove damaged basemap…"sv, // en
        "Quitar el mapa dañado…"sv, // es
        "Supprimer le fond endommagé…"sv, // fr
        "Удалить повреждённую карту мира…"sv, // ru
        "Defekte Weltkarte entfernen…"sv, // de
        "Remover mapa danificado…"sv, // pt
        "Elimina carta base danneggiata…"sv, // it
        "Beschadigde wereldkaart wissen…"sv, // nl
        "Fjern skadet verdenskart…"sv, // nb
        "Ta bort skadad världskarta…"sv, // sv
        "Poista vioittunut maailmankartta…"sv, // fi
        "破損した基本図を削除…"sv, // ja
        "손상된 기본 지도 삭제…"sv, // ko
        "Usuń uszkodzoną mapę świata…"sv, // pl
        "Видалити пошкоджену карту світу…"sv, // uk
        "Bozuk dünya haritasını kaldır…"sv, // tr
        "إزالة الخريطة التالفة…"sv, // ar
        "Αφαίρεση κατεστραμμένου χάρτη…"sv, // el
        "移除损坏的底图…"sv, // zh
        "حذف نقشه آسیب‌دیده…"sv, // fa
        "Уклони оштећену карту света…"sv, // sr
        "Odebrat poškozenou mapu světa…"sv, // cs
        "Elimină harta deteriorată…"sv, // ro
        "Sérült világtérkép eltávolítása…"sv, // hu
    },
    {
        "Remove from cart"sv, // en
        "Quitar de la cesta"sv, // es
        "Retirer du panier"sv, // fr
        "Убрать из корзины"sv, // ru
        "Entfernen"sv, // de
        "Remover do carrinho"sv, // pt
        "Togli dal carrello"sv, // it
        "Uit winkelwagen"sv, // nl
        "Fjern fra kurven"sv, // nb
        "Ta bort ur varukorgen"sv, // sv
        "Poista korista"sv, // fi
        "カートから削除"sv, // ja
        "장바구니에서 빼기"sv, // ko
        "Usuń z koszyka"sv, // pl
        "Прибрати з кошика"sv, // uk
        "Sepetten çıkar"sv, // tr
        "أزل من السلة"sv, // ar
        "Αφαίρεση από καλάθι"sv, // el
        "从购物车移除"sv, // zh
        "حذف از سبد"sv, // fa
        "Уклони из корпе"sv, // sr
        "Odebrat z košíku"sv, // cs
        "Scoate din coș"sv, // ro
        "Eltávolítás"sv, // hu
    },
    {
        "Remove unavailable charts or reload the catalogue"sv, // en
        "Quita las cartas no disponibles o recarga el catálogo"sv, // es
        "Retirez les cartes indisponibles ou rechargez le catalogue"sv, // fr
        "Уберите недоступные карты или обновите каталог"sv, // ru
        "Nicht verfügbare Karten entfernen oder Katalog neu laden"sv, // de
        "Remova cartas indisponíveis ou recarregue o catálogo"sv, // pt
        "Rimuovi le carte non disponibili o ricarica il catalogo"sv, // it
        "Verwijder ontbrekende kaarten of herlaad de catalogus"sv, // nl
        "Fjern utilgjengelige kart eller last katalogen på nytt"sv, // nb
        "Ta bort otillgängliga sjökort eller läs in katalogen igen"sv, // sv
        "Poista puuttuvat kartat tai lataa luettelo uudelleen"sv, // fi
        "利用できない海図を削除するかカタログを再読み込み"sv, // ja
        "사용할 수 없는 해도를 빼거나 목록을 다시 불러오세요"sv, // ko
        "Usuń niedostępne mapy lub odśwież katalog"sv, // pl
        "Вилучіть недоступні карти або оновіть каталог"sv, // uk
        "Eksik haritaları kaldırın veya kataloğu yenileyin"sv, // tr
        "أزل الخرائط غير المتاحة أو حدّث الفهرس"sv, // ar
        "Αφαιρέστε μη διαθέσιμους χάρτες ή ανανεώστε τον κατάλογο"sv, // el
        "移除不可用海图或刷新目录"sv, // zh
        "نقشه‌های ناموجود را حذف یا فهرست را تازه کنید"sv, // fa
        "Уклоните недоступне карте или освежите каталог"sv, // sr
        "Odeberte nedostupné mapy nebo obnovte katalog"sv, // cs
        "Eliminați hărțile indisponibile sau reîncărcați catalogul"sv, // ro
        "Távolítsa el a hiányzó térképeket vagy frissítse a katalógust"sv, // hu
    },
    {
        "Remove world basemap"sv, // en
        "Quitar el mapa mundial"sv, // es
        "Supprimer le fond mondial"sv, // fr
        "Удалить карту мира"sv, // ru
        "Weltkarte entfernen"sv, // de
        "Remover mapa mundial"sv, // pt
        "Elimina carta base mondiale"sv, // it
        "Wereldkaart wissen"sv, // nl
        "Fjern verdenskartet"sv, // nb
        "Ta bort världskartan"sv, // sv
        "Poista maailmankartta"sv, // fi
        "世界基本図を削除"sv, // ja
        "세계 기본 지도 삭제"sv, // ko
        "Usuń mapę świata"sv, // pl
        "Видалити карту світу"sv, // uk
        "Dünya haritasını kaldır"sv, // tr
        "إزالة خريطة العالم"sv, // ar
        "Αφαίρεση παγκόσμιου χάρτη"sv, // el
        "移除世界底图"sv, // zh
        "حذف نقشه جهان"sv, // fa
        "Уклони карту света"sv, // sr
        "Odebrat mapu světa"sv, // cs
        "Elimină harta lumii"sv, // ro
        "Világtérkép eltávolítása"sv, // hu
    },
    {
        "Rename"sv, // en
        "Renombrar"sv, // es
        "Renommer"sv, // fr
        "Название"sv, // ru
        "Umbenennen"sv, // de
        "Renomear"sv, // pt
        "Rinomina"sv, // it
        "Hernoem"sv, // nl
        "Gi nytt navn"sv, // nb
        "Byt namn"sv, // sv
        "Nimeä"sv, // fi
        "名前変更"sv, // ja
        "이름 변경"sv, // ko
        "Zmień nazwę"sv, // pl
        "Перейменувати"sv, // uk
        "Ad değiştir"sv, // tr
        "تغيير الاسم"sv, // ar
        "Μετονομασία"sv, // el
        "重命名"sv, // zh
        "تغییر نام"sv, // fa
        "Преименуј"sv, // sr
        "Přejmenovat"sv, // cs
        "Redenumește"sv, // ro
        "Átnevezés"sv, // hu
    },
    {
        "Repair installation"sv, // en
        "Reparar instalación"sv, // es
        "Réparer l’installation"sv, // fr
        "Восстановить установку"sv, // ru
        "Installation reparieren"sv, // de
        "Reparar instalação"sv, // pt
        "Ripara installazione"sv, // it
        "Installatie herstellen"sv, // nl
        "Reparer installasjonen"sv, // nb
        "Reparera installationen"sv, // sv
        "Korjaa asennus"sv, // fi
        "インストールを修復"sv, // ja
        "설치 복구"sv, // ko
        "Napraw instalację"sv, // pl
        "Відновити встановлення"sv, // uk
        "Kurulumu onar"sv, // tr
        "إصلاح التثبيت"sv, // ar
        "Επιδιόρθωση εγκατάστασης"sv, // el
        "修复安装"sv, // zh
        "ترمیم نصب"sv, // fa
        "Поправи инсталацију"sv, // sr
        "Opravit instalaci"sv, // cs
        "Repară instalarea"sv, // ro
        "Telepítés javítása"sv, // hu
    },
    {
        "Replaced"sv, // en
        "Sustituida"sv, // es
        "Remplacée"sv, // fr
        "Заменена"sv, // ru
        "Ersetzt"sv, // de
        "Substituída"sv, // pt
        "Sostituita"sv, // it
        "Vervangen"sv, // nl
        "Erstattet"sv, // nb
        "Ersatt"sv, // sv
        "Korvattu"sv, // fi
        "置換済み"sv, // ja
        "대체됨"sv, // ko
        "Zastąpiona"sv, // pl
        "Замінена"sv, // uk
        "Değiştirildi"sv, // tr
        "مستبدلة"sv, // ar
        "Αντικαταστάθηκε"sv, // el
        "已替换"sv, // zh
        "جایگزین شده"sv, // fa
        "Замењена"sv, // sr
        "Nahrazena"sv, // cs
        "Înlocuită"sv, // ro
        "Lecserélve"sv, // hu
    },
    {
        "Requested"sv, // en
        "Solicitado"sv, // es
        "Demandé"sv, // fr
        "Запрошено"sv, // ru
        "Angefordert"sv, // de
        "Solicitado"sv, // pt
        "Richiesto"sv, // it
        "Gevraagd"sv, // nl
        "Forespurt"sv, // nb
        "Begärd"sv, // sv
        "Pyydetty"sv, // fi
        "要求値"sv, // ja
        "요청"sv, // ko
        "Żądane"sv, // pl
        "Запитано"sv, // uk
        "İstenen"sv, // tr
        "المطلوب"sv, // ar
        "Αίτημα"sv, // el
        "请求值"sv, // zh
        "درخواستی"sv, // fa
        "Тражено"sv, // sr
        "Požadováno"sv, // cs
        "Solicitat"sv, // ro
        "Kért"sv, // hu
    },
    {
        "Required"sv, // en
        "Obligatorio"sv, // es
        "Requis"sv, // fr
        "Обязательно"sv, // ru
        "Erforderlich"sv, // de
        "Obrigatório"sv, // pt
        "Obbligatorio"sv, // it
        "Vereist"sv, // nl
        "Påkrevd"sv, // nb
        "Krävs"sv, // sv
        "Pakollinen"sv, // fi
        "必須"sv, // ja
        "필수"sv, // ko
        "Wymagane"sv, // pl
        "Обов’язково"sv, // uk
        "Gerekli"sv, // tr
        "مطلوب"sv, // ar
        "Απαραίτητο"sv, // el
        "必需"sv, // zh
        "ضروری"sv, // fa
        "Обавезно"sv, // sr
        "Povinné"sv, // cs
        "Obligatoriu"sv, // ro
        "Kötelező"sv, // hu
    },
    {
        "Reroute"sv, // en
        "Recalcular"sv, // es
        "Recalculer"sv, // fr
        "Пересчёт"sv, // ru
        "Neu planen"sv, // de
        "Recalcular"sv, // pt
        "Ricalcola"sv, // it
        "Herbereken"sv, // nl
        "Beregn på nytt"sv, // nb
        "Räkna om"sv, // sv
        "Laske reitti"sv, // fi
        "再探索"sv, // ja
        "재탐색"sv, // ko
        "Przelicz"sv, // pl
        "Перерахунок"sv, // uk
        "Yenile"sv, // tr
        "إعادة حساب"sv, // ar
        "Νέα χάραξη"sv, // el
        "重新规划"sv, // zh
        "مسیریابی"sv, // fa
        "Прерачунај"sv, // sr
        "Přepočítat"sv, // cs
        "Recalculează"sv, // ro
        "Újratervezés"sv, // hu
    },
    {
        "Reset"sv, // en
        "Reiniciar"sv, // es
        "Réinit."sv, // fr
        "Сброс"sv, // ru
        "Zurücksetzen"sv, // de
        "Repor"sv, // pt
        "Azzera"sv, // it
        "Herstel"sv, // nl
        "Nullstill"sv, // nb
        "Återställ"sv, // sv
        "Palauta"sv, // fi
        "リセット"sv, // ja
        "초기화"sv, // ko
        "Reset"sv, // pl
        "Скинути"sv, // uk
        "Sıfırla"sv, // tr
        "إعادة ضبط"sv, // ar
        "Επαναφ."sv, // el
        "重置"sv, // zh
        "بازنشانی"sv, // fa
        "Ресетуј"sv, // sr
        "Obnovit"sv, // cs
        "Reset"sv, // ro
        "Alaphelyzet"sv, // hu
    },
    {
        "Reset to center"sv, // en
        "Centrar"sv, // es
        "Recentrer"sv, // fr
        "В центр"sv, // ru
        "Zentrieren"sv, // de
        "Centrar"sv, // pt
        "Ricentra"sv, // it
        "Centreren"sv, // nl
        "Sentrer"sv, // nb
        "Centrera"sv, // sv
        "Keskitä"sv, // fi
        "中央に戻す"sv, // ja
        "중앙으로"sv, // ko
        "Wyśrodkuj"sv, // pl
        "У центр"sv, // uk
        "Ortala"sv, // tr
        "توسيط"sv, // ar
        "Στο κέντρο"sv, // el
        "回到中心"sv, // zh
        "مرکز"sv, // fa
        "Центрирај"sv, // sr
        "Na střed"sv, // cs
        "Centrează"sv, // ro
        "Középre"sv, // hu
    },
    {
        "Resume"sv, // en
        "Continuar"sv, // es
        "Reprendre"sv, // fr
        "Продолжить"sv, // ru
        "Fortsetzen"sv, // de
        "Retomar"sv, // pt
        "Riprendi"sv, // it
        "Hervat"sv, // nl
        "Fortsett"sv, // nb
        "Fortsätt"sv, // sv
        "Jatka"sv, // fi
        "再開"sv, // ja
        "계속"sv, // ko
        "Wznów"sv, // pl
        "Продовжити"sv, // uk
        "Sürdür"sv, // tr
        "استئناف"sv, // ar
        "Συνέχεια"sv, // el
        "继续"sv, // zh
        "ادامه"sv, // fa
        "Настави"sv, // sr
        "Pokračovat"sv, // cs
        "Continuă"sv, // ro
        "Folytatás"sv, // hu
    },
    {
        "Retry"sv, // en
        "Reintentar"sv, // es
        "Réessayer"sv, // fr
        "Повторить"sv, // ru
        "Erneut versuchen"sv, // de
        "Tentar novamente"sv, // pt
        "Riprova"sv, // it
        "Opnieuw"sv, // nl
        "Prøv igjen"sv, // nb
        "Försök igen"sv, // sv
        "Yritä uudelleen"sv, // fi
        "再試行"sv, // ja
        "다시 시도"sv, // ko
        "Ponów"sv, // pl
        "Повторити"sv, // uk
        "Yeniden dene"sv, // tr
        "إعادة المحاولة"sv, // ar
        "Επανάληψη"sv, // el
        "重试"sv, // zh
        "تلاش مجدد"sv, // fa
        "Покушај поново"sv, // sr
        "Zkusit znovu"sv, // cs
        "Reîncercare"sv, // ro
        "Újra"sv, // hu
    },
    {
        "Retrying download"sv, // en
        "Reintentando descarga"sv, // es
        "Nouvel essai"sv, // fr
        "Повтор загрузки"sv, // ru
        "Erneuter Download"sv, // de
        "A tentar novamente"sv, // pt
        "Nuovo tentativo"sv, // it
        "Opnieuw downloaden"sv, // nl
        "Prøver på nytt"sv, // nb
        "Försöker igen"sv, // sv
        "Yritetään uudelleen"sv, // fi
        "再ダウンロード中"sv, // ja
        "다운로드 재시도 중"sv, // ko
        "Ponowne pobieranie"sv, // pl
        "Повтор завантаження"sv, // uk
        "Yeniden indiriliyor"sv, // tr
        "إعادة محاولة التنزيل"sv, // ar
        "Νέα προσπάθεια λήψης"sv, // el
        "正在重试下载"sv, // zh
        "تلاش دوباره برای دانلود"sv, // fa
        "Нови покушај"sv, // sr
        "Nový pokus o stažení"sv, // cs
        "Se reîncearcă descărcarea"sv, // ro
        "Új letöltési kísérlet"sv, // hu
    },
    {
        "Reverse"sv, // en
        "Invertir"sv, // es
        "Inverser"sv, // fr
        "Обратить"sv, // ru
        "Umkehren"sv, // de
        "Inverter"sv, // pt
        "Inverti"sv, // it
        "Omkeren"sv, // nl
        "Snu"sv, // nb
        "Vänd"sv, // sv
        "Käännä"sv, // fi
        "反転"sv, // ja
        "반전"sv, // ko
        "Odwróć"sv, // pl
        "Обернути"sv, // uk
        "Ters çevir"sv, // tr
        "عكس"sv, // ar
        "Αντιστροφή"sv, // el
        "反向"sv, // zh
        "معکوس"sv, // fa
        "Обрни"sv, // sr
        "Obrátit"sv, // cs
        "Inversează"sv, // ro
        "Fordítás"sv, // hu
    },
    {
        "Review"sv, // en
        "Revisar"sv, // es
        "Vérifier"sv, // fr
        "Проверка"sv, // ru
        "Prüfen"sv, // de
        "Rever"sv, // pt
        "Rivedi"sv, // it
        "Controle"sv, // nl
        "Sjekk"sv, // nb
        "Granska"sv, // sv
        "Tarkista"sv, // fi
        "確認"sv, // ja
        "검토"sv, // ko
        "Sprawdź"sv, // pl
        "Перевірити"sv, // uk
        "Gözden geçir"sv, // tr
        "مراجعة"sv, // ar
        "Έλεγχος"sv, // el
        "检查"sv, // zh
        "بازبینی"sv, // fa
        "Преглед"sv, // sr
        "Kontrola"sv, // cs
        "Revizuire"sv, // ro
        "Áttekintés"sv, // hu
    },
    {
        "Review and finish"sv, // en
        "Revisar y finalizar"sv, // es
        "Vérifier et terminer"sv, // fr
        "Проверка настроек"sv, // ru
        "Prüfen und abschließen"sv, // de
        "Rever e concluir"sv, // pt
        "Verifica e termina"sv, // it
        "Controleren en afronden"sv, // nl
        "Se gjennom og fullfør"sv, // nb
        "Granska och slutför"sv, // sv
        "Tarkista ja viimeistele"sv, // fi
        "確認して完了"sv, // ja
        "확인 및 완료"sv, // ko
        "Sprawdź i zakończ"sv, // pl
        "Перевірка налаштувань"sv, // uk
        "Gözden geçir ve bitir"sv, // tr
        "المراجعة والإنهاء"sv, // ar
        "Έλεγχος και ολοκλήρωση"sv, // el
        "检查并完成"sv, // zh
        "بررسی و پایان"sv, // fa
        "Преглед и завршетак"sv, // sr
        "Kontrola a dokončení"sv, // cs
        "Verificare și finalizare"sv, // ro
        "Ellenőrzés és befejezés"sv, // hu
    },
    {
        "Review cart"sv, // en
        "Ver cesta"sv, // es
        "Voir le panier"sv, // fr
        "Проверить корзину"sv, // ru
        "Auswahl prüfen"sv, // de
        "Rever carrinho"sv, // pt
        "Vedi carrello"sv, // it
        "Winkelwagen bekijken"sv, // nl
        "Se handlekurven"sv, // nb
        "Visa varukorg"sv, // sv
        "Tarkista kori"sv, // fi
        "カートを確認"sv, // ja
        "장바구니 확인"sv, // ko
        "Sprawdź koszyk"sv, // pl
        "Перевірити кошик"sv, // uk
        "Sepeti incele"sv, // tr
        "مراجعة السلة"sv, // ar
        "Έλεγχος καλαθιού"sv, // el
        "查看购物车"sv, // zh
        "بررسی سبد"sv, // fa
        "Преглед корпе"sv, // sr
        "Zkontrolovat košík"sv, // cs
        "Verifică coșul"sv, // ro
        "Kosár áttekintése"sv, // hu
    },
    {
        "Rotation"sv, // en
        "Rotación"sv, // es
        "Rotation"sv, // fr
        "Поворот"sv, // ru
        "Drehung"sv, // de
        "Rotação"sv, // pt
        "Rotazione"sv, // it
        "Rotatie"sv, // nl
        "Rotasjon"sv, // nb
        "Rotation"sv, // sv
        "Kierto"sv, // fi
        "回転"sv, // ja
        "회전"sv, // ko
        "Obrót"sv, // pl
        "Поворот"sv, // uk
        "Dönüş"sv, // tr
        "الدوران"sv, // ar
        "Περιστροφή"sv, // el
        "旋转"sv, // zh
        "چرخش"sv, // fa
        "Ротација"sv, // sr
        "Otočení"sv, // cs
        "Rotire"sv, // ro
        "Forgatás"sv, // hu
    },
    {
        "Routes"sv, // en
        "Rutas"sv, // es
        "Routes"sv, // fr
        "Маршруты"sv, // ru
        "Routen"sv, // de
        "Rotas"sv, // pt
        "Rotte"sv, // it
        "Routes"sv, // nl
        "Ruter"sv, // nb
        "Rutter"sv, // sv
        "Reitit"sv, // fi
        "航路"sv, // ja
        "항로"sv, // ko
        "Trasy"sv, // pl
        "Маршрути"sv, // uk
        "Rotalar"sv, // tr
        "المسارات"sv, // ar
        "Πορείες"sv, // el
        "航线"sv, // zh
        "مسیرها"sv, // fa
        "Руте"sv, // sr
        "Trasy"sv, // cs
        "Rute"sv, // ro
        "Útvonalak"sv, // hu
    },
    {
        "Routing settings"sv, // en
        "Ajustes de ruta"sv, // es
        "Réglages de route"sv, // fr
        "Настройки маршрута"sv, // ru
        "Routeneinstellungen"sv, // de
        "Opções de rota"sv, // pt
        "Opzioni di rotta"sv, // it
        "Route-instellingen"sv, // nl
        "Ruteinnstillinger"sv, // nb
        "Ruttinställningar"sv, // sv
        "Reittiasetukset"sv, // fi
        "航路設定"sv, // ja
        "항로 설정"sv, // ko
        "Ustawienia trasy"sv, // pl
        "Налаштування маршруту"sv, // uk
        "Rota ayarları"sv, // tr
        "إعدادات المسار"sv, // ar
        "Ρυθμίσεις πορείας"sv, // el
        "航线设置"sv, // zh
        "تنظیمات مسیر"sv, // fa
        "Подешавања руте"sv, // sr
        "Nastavení trasy"sv, // cs
        "Setări rută"sv, // ro
        "Útvonalbeállítások"sv, // hu
    },
    {
        "S-101 portrayal missing"sv, // en
        "Falta la presentación S-101"sv, // es
        "Présentation S-101 absente"sv, // fr
        "Нет отображения S-101"sv, // ru
        "S-101-Darstellung fehlt"sv, // de
        "Falta a apresentação S-101"sv, // pt
        "Manca la presentazione S-101"sv, // it
        "S-101-weergave ontbreekt"sv, // nl
        "S-101-visning mangler"sv, // nb
        "S-101-presentation saknas"sv, // sv
        "S-101-esitystapa puuttuu"sv, // fi
        "S-101表示がありません"sv, // ja
        "S-101 표시 없음"sv, // ko
        "Brak prezentacji S-101"sv, // pl
        "Немає відображення S-101"sv, // uk
        "S-101 gösterimi eksik"sv, // tr
        "عرض S-101 غير متوفر"sv, // ar
        "Λείπει η απεικόνιση S-101"sv, // el
        "缺少 S-101 显示方案"sv, // zh
        "نمایش S-101 موجود نیست"sv, // fa
        "Nedostaje S-101 prikaz"sv, // sr
        "Chybí zobrazení S-101"sv, // cs
        "Lipsește prezentarea S-101"sv, // ro
        "Hiányzik az S-101 megjelenítés"sv, // hu
    },
    {
        "Safety change failed"sv, // en
        "Error al cambiar seguridad"sv, // es
        "Échec du réglage de sécurité"sv, // fr
        "Ошибка смены параметров безопасности"sv, // ru
        "Sicherheitsänderung fehlgeschlagen"sv, // de
        "Falha na alteração de segurança"sv, // pt
        "Modifica sicurezza fallita"sv, // it
        "Veiligheidswijziging mislukt"sv, // nl
        "Sikkerhetsendring feilet"sv, // nb
        "Säkerhetsändring misslyckades"sv, // sv
        "Turvamuutos epäonnistui"sv, // fi
        "安全設定変更失敗"sv, // ja
        "안전 설정 변경 실패"sv, // ko
        "Błąd zmiany zabezpieczeń"sv, // pl
        "Помилка зміни безпеки"sv, // uk
        "Emniyet değişikliği başarısız"sv, // tr
        "فشل تغيير الأمان"sv, // ar
        "Αποτυχία αλλαγής ασφαλείας"sv, // el
        "安全设置更改失败"sv, // zh
        "تغییر ایمنی ناموفق"sv, // fa
        "Грешка промене безбедности"sv, // sr
        "Změna bezpečnosti selhala"sv, // cs
        "Modificare de siguranță eșuată"sv, // ro
        "Sikertelen biztonsági módosítás"sv, // hu
    },
    {
        "Safety change pending"sv, // en
        "Cambio de seguridad pendiente"sv, // es
        "Sécurité en attente"sv, // fr
        "Изменение безопасности ожидается"sv, // ru
        "Sicherheitsänderung ausstehend"sv, // de
        "Alteração de segurança pendente"sv, // pt
        "Modifica sicurezza in attesa"sv, // it
        "Veiligheidswijziging in afwachting"sv, // nl
        "Venter på sikkerhetsendring"sv, // nb
        "Väntar på säkerhetsändring"sv, // sv
        "Turvamuutos odottaa"sv, // fi
        "安全設定変更待ち"sv, // ja
        "안전 설정 변경 대기"sv, // ko
        "Oczekiwanie na zmianę zabezpieczeń"sv, // pl
        "Зміна безпеки очікується"sv, // uk
        "Emniyet değişikliği bekliyor"sv, // tr
        "تغيير الأمان معلق"sv, // ar
        "Εκκρεμεί αλλαγή ασφαλείας"sv, // el
        "安全设置等待生效"sv, // zh
        "تغییر ایمنی در انتظار"sv, // fa
        "Промена безбедности чека"sv, // sr
        "Čeká se na změnu bezpečnosti"sv, // cs
        "Modificare de siguranță în așteptare"sv, // ro
        "Függő biztonsági módosítás"sv, // hu
    },
    {
        "Safety contour"sv, // en
        "Isóbata de seguridad"sv, // es
        "Isobathe de sécurité"sv, // fr
        "Безопасная изобата"sv, // ru
        "Sicherheitskontur"sv, // de
        "Isóbata de segurança"sv, // pt
        "Isobata di sicurezza"sv, // it
        "Veiligheidscontour"sv, // nl
        "Sikkerhetskontur"sv, // nb
        "Säkerhetskontur"sv, // sv
        "Turvakäyrä"sv, // fi
        "安全等深線"sv, // ja
        "안전 등심선"sv, // ko
        "Izobata bezpieczeństwa"sv, // pl
        "Безпечна ізобата"sv, // uk
        "Emniyet konturu"sv, // tr
        "خط عمق الأمان"sv, // ar
        "Ισοβαθής ασφαλείας"sv, // el
        "安全等深线"sv, // zh
        "خط عمق ایمن"sv, // fa
        "Безбедносна изобата"sv, // sr
        "Bezpečnostní izobata"sv, // cs
        "Izobată de siguranță"sv, // ro
        "Biztonsági mélységvonal"sv, // hu
    },
    {
        "Safety depth"sv, // en
        "Profundidad de seguridad"sv, // es
        "Profondeur de sécurité"sv, // fr
        "Безопасная глубина"sv, // ru
        "Sicherheitstiefe"sv, // de
        "Profundidade de segurança"sv, // pt
        "Profondità di sicurezza"sv, // it
        "Veilige diepte"sv, // nl
        "Sikkerhetsdybde"sv, // nb
        "Säkerhetsdjup"sv, // sv
        "Turvasyvyys"sv, // fi
        "安全水深"sv, // ja
        "안전 수심"sv, // ko
        "Bezpieczna głębokość"sv, // pl
        "Безпечна глибина"sv, // uk
        "Emniyet derinliği"sv, // tr
        "عمق الأمان"sv, // ar
        "Βάθος ασφαλείας"sv, // el
        "安全水深"sv, // zh
        "عمق ایمن"sv, // fa
        "Безбедна дубина"sv, // sr
        "Bezpečná hloubka"sv, // cs
        "Adâncime de siguranță"sv, // ro
        "Biztonsági mélység"sv, // hu
    },
    {
        "Sailing yacht"sv, // en
        "Velero"sv, // es
        "Voilier"sv, // fr
        "Парусная яхта"sv, // ru
        "Segelyacht"sv, // de
        "Veleiro"sv, // pt
        "Barca a vela"sv, // it
        "Zeiljacht"sv, // nl
        "Seilbåt"sv, // nb
        "Segelbåt"sv, // sv
        "Purjevene"sv, // fi
        "ヨット"sv, // ja
        "세일링 요트"sv, // ko
        "Jacht żaglowy"sv, // pl
        "Вітрильна яхта"sv, // uk
        "Yelkenli"sv, // tr
        "يخت شراعي"sv, // ar
        "Ιστιοπλοϊκό"sv, // el
        "帆船"sv, // zh
        "قایق بادبانی"sv, // fa
        "Једрилица"sv, // sr
        "Plachetnice"sv, // cs
        "Velier"sv, // ro
        "Vitorlás"sv, // hu
    },
    {
        "Save"sv, // en
        "Guardar"sv, // es
        "Enregistrer"sv, // fr
        "Сохранить"sv, // ru
        "Speichern"sv, // de
        "Guardar"sv, // pt
        "Salva"sv, // it
        "Opslaan"sv, // nl
        "Lagre"sv, // nb
        "Spara"sv, // sv
        "Tallenna"sv, // fi
        "保存"sv, // ja
        "저장"sv, // ko
        "Zapisz"sv, // pl
        "Зберегти"sv, // uk
        "Kaydet"sv, // tr
        "حفظ"sv, // ar
        "Αποθήκευση"sv, // el
        "保存"sv, // zh
        "ذخیره"sv, // fa
        "Сачувај"sv, // sr
        "Uložit"sv, // cs
        "Salvează"sv, // ro
        "Mentés"sv, // hu
    },
    {
        "Save mark"sv, // en
        "Guardar marca"sv, // es
        "Mémoriser"sv, // fr
        "В метки"sv, // ru
        "Marke sichern"sv, // de
        "Salvar marca"sv, // pt
        "Salva segno"sv, // it
        "Markeer"sv, // nl
        "Lagre merke"sv, // nb
        "Spara märke"sv, // sv
        "Tallenna"sv, // fi
        "マーク保存"sv, // ja
        "표지 저장"sv, // ko
        "Zapisz znak"sv, // pl
        "До міток"sv, // uk
        "İşareti kaydet"sv, // tr
        "حفظ علامة"sv, // ar
        "Αποθήκευση"sv, // el
        "保存标记"sv, // zh
        "ذخیره نشان"sv, // fa
        "Сачувај знак"sv, // sr
        "Uložit značku"sv, // cs
        "Salvează marcaj"sv, // ro
        "Jel mentése"sv, // hu
    },
    {
        "Saved"sv, // en
        "Guardado"sv, // es
        "Enregistré"sv, // fr
        "Сохранено"sv, // ru
        "Gespeichert"sv, // de
        "Salvo"sv, // pt
        "Salvato"sv, // it
        "Opgeslagen"sv, // nl
        "Lagret"sv, // nb
        "Sparat"sv, // sv
        "Tallennettu"sv, // fi
        "保存済み"sv, // ja
        "저장됨"sv, // ko
        "Zapisano"sv, // pl
        "Збережено"sv, // uk
        "Kaydedildi"sv, // tr
        "تم الحفظ"sv, // ar
        "Αποθηκεύτηκε"sv, // el
        "已保存"sv, // zh
        "ذخیره شد"sv, // fa
        "Сачувано"sv, // sr
        "Uloženo"sv, // cs
        "Salvat"sv, // ro
        "Mentve"sv, // hu
    },
    {
        "Saved network mode"sv, // en
        "Modo de red guardado"sv, // es
        "Mode réseau enregistré"sv, // fr
        "Сохранённый режим сети"sv, // ru
        "Gespeicherter Netzwerkmodus"sv, // de
        "Modo de rede guardado"sv, // pt
        "Modalità di rete salvata"sv, // it
        "Opgeslagen netwerkmodus"sv, // nl
        "Lagret nettverksmodus"sv, // nb
        "Sparat nätverksläge"sv, // sv
        "Tallennettu verkkotila"sv, // fi
        "保存した接続モード"sv, // ja
        "저장된 연결 모드"sv, // ko
        "Zapisany tryb sieci"sv, // pl
        "Збережений режим мережі"sv, // uk
        "Kayıtlı ağ modu"sv, // tr
        "وضع الشبكة المحفوظ"sv, // ar
        "Αποθηκευμένη λειτουργία"sv, // el
        "已保存的网络模式"sv, // zh
        "حالت ذخیره‌شده شبکه"sv, // fa
        "Сачуван режим мреже"sv, // sr
        "Uložený režim sítě"sv, // cs
        "Mod de rețea salvat"sv, // ro
        "Mentett hálózati mód"sv, // hu
    },
    {
        "Saving to disk"sv, // en
        "Guardando en disco"sv, // es
        "Enregistrement"sv, // fr
        "Запись на диск"sv, // ru
        "Speichern"sv, // de
        "A guardar no disco"sv, // pt
        "Salvataggio su disco"sv, // it
        "Opslaan op schijf"sv, // nl
        "Lagrer på disk"sv, // nb
        "Sparar på disk"sv, // sv
        "Tallennetaan levylle"sv, // fi
        "ディスクに保存中"sv, // ja
        "디스크에 저장 중"sv, // ko
        "Zapis na dysku"sv, // pl
        "Запис на диск"sv, // uk
        "Diske yazılıyor"sv, // tr
        "حفظ على القرص"sv, // ar
        "Αποθήκευση στον δίσκο"sv, // el
        "正在写入磁盘"sv, // zh
        "ذخیره روی دیسک"sv, // fa
        "Упис на диск"sv, // sr
        "Ukládání na disk"sv, // cs
        "Salvare pe disc"sv, // ro
        "Lemezre mentés"sv, // hu
    },
    {
        "Scale"sv, // en
        "Escala"sv, // es
        "Échelle"sv, // fr
        "Масштаб"sv, // ru
        "Maßstab"sv, // de
        "Escala"sv, // pt
        "Scala"sv, // it
        "Schaal"sv, // nl
        "Målestokk"sv, // nb
        "Skala"sv, // sv
        "Mittakaava"sv, // fi
        "縮尺"sv, // ja
        "축척"sv, // ko
        "Skala"sv, // pl
        "Масштаб"sv, // uk
        "Ölçek"sv, // tr
        "المقياس"sv, // ar
        "Κλίμακα"sv, // el
        "比例尺"sv, // zh
        "مقیاس"sv, // fa
        "Размера"sv, // sr
        "Měřítko"sv, // cs
        "Scară"sv, // ro
        "Méretarány"sv, // hu
    },
    {
        "Scale unknown"sv, // en
        "Escala desconocida"sv, // es
        "Échelle inconnue"sv, // fr
        "Масштаб неизвестен"sv, // ru
        "Maßstab unbekannt"sv, // de
        "Escala desconhecida"sv, // pt
        "Scala sconosciuta"sv, // it
        "Schaal onbekend"sv, // nl
        "Ukjent målestokk"sv, // nb
        "Okänd skala"sv, // sv
        "Tuntematon mittakaava"sv, // fi
        "縮尺不明"sv, // ja
        "축척 미상"sv, // ko
        "Skala nieznana"sv, // pl
        "Масштаб невідомий"sv, // uk
        "Ölçek bilinmiyor"sv, // tr
        "المقياس مجهول"sv, // ar
        "Άγνωστη κλίμακα"sv, // el
        "比例尺未知"sv, // zh
        "مقیاس نامشخص"sv, // fa
        "Непозната размера"sv, // sr
        "Neznámé měřítko"sv, // cs
        "Scară necunoscută"sv, // ro
        "Ismeretlen méretarány"sv, // hu
    },
    {
        "Seabed exaggeration"sv, // en
        "Exageración del fondo"sv, // es
        "Exagération du fond"sv, // fr
        "Усиление глубин"sv, // ru
        "Tiefenüberhöhung"sv, // de
        "Exagero do fundo"sv, // pt
        "Esagerazione fondale"sv, // it
        "Dieptevergroting"sv, // nl
        "Dybdeforsterkning"sv, // nb
        "Djupförstärkning"sv, // sv
        "Syvyyskerroin"sv, // fi
        "海底強調"sv, // ja
        "해저 과장"sv, // ko
        "Skala głębokości"sv, // pl
        "Посилення глибин"sv, // uk
        "Derinlik abartısı"sv, // tr
        "تضخيم العمق"sv, // ar
        "Ενίσχυση βάθους"sv, // el
        "海底夸张系数"sv, // zh
        "بزرگنمایی عمق"sv, // fa
        "Појачање дубине"sv, // sr
        "Zvýraznění hloubky"sv, // cs
        "Exagerare fund"sv, // ro
        "Mélységi szorzó"sv, // hu
    },
    {
        "Seabed relief"sv, // en
        "Relieve marino"sv, // es
        "Relief sous-marin"sv, // fr
        "Рельеф дна"sv, // ru
        "Meeresboden"sv, // de
        "Relevo submarino"sv, // pt
        "Rilievo del fondale"sv, // it
        "Zeebodemreliëf"sv, // nl
        "Havbunn"sv, // nb
        "Havsbotten"sv, // sv
        "Merenpohja"sv, // fi
        "海底地形"sv, // ja
        "해저 지형"sv, // ko
        "Rzeźba dna"sv, // pl
        "Рельєф дна"sv, // uk
        "Deniz tabanı"sv, // tr
        "تضاريس القاع"sv, // ar
        "Ανάγλυφο βυθού"sv, // el
        "海底地形"sv, // zh
        "ناهمواری بستر"sv, // fa
        "Рељеф дна"sv, // sr
        "Reliéf dna"sv, // cs
        "Relief submarin"sv, // ro
        "Tengerfenék"sv, // hu
    },
    {
        "Search"sv, // en
        "Buscar"sv, // es
        "Rechercher"sv, // fr
        "Поиск"sv, // ru
        "Suchen"sv, // de
        "Pesquisar"sv, // pt
        "Cerca"sv, // it
        "Zoeken"sv, // nl
        "Søk"sv, // nb
        "Sök"sv, // sv
        "Hae"sv, // fi
        "検索"sv, // ja
        "검색"sv, // ko
        "Szukaj"sv, // pl
        "Пошук"sv, // uk
        "Ara"sv, // tr
        "بحث"sv, // ar
        "Αναζήτηση"sv, // el
        "搜索"sv, // zh
        "جستجو"sv, // fa
        "Претрага"sv, // sr
        "Hledat"sv, // cs
        "Caută"sv, // ro
        "Keresés"sv, // hu
    },
    {
        "Search limit"sv, // en
        "Límite de búsqueda"sv, // es
        "Limite de recherche"sv, // fr
        "Лимит поиска"sv, // ru
        "Suchlimit"sv, // de
        "Limite da busca"sv, // pt
        "Limite ricerca"sv, // it
        "Zoeklimiet"sv, // nl
        "Søkegrense"sv, // nb
        "Sökgräns"sv, // sv
        "Hakuraja"sv, // fi
        "探索上限"sv, // ja
        "검색 한도"sv, // ko
        "Limit wyszukiwania"sv, // pl
        "Межа пошуку"sv, // uk
        "Arama sınırı"sv, // tr
        "حد البحث"sv, // ar
        "Όριο αναζήτησης"sv, // el
        "搜索上限"sv, // zh
        "حد جستجو"sv, // fa
        "Лимит претраге"sv, // sr
        "Limit hledání"sv, // cs
        "Limită căutare"sv, // ro
        "Keresési korlát"sv, // hu
    },
    {
        "Select on map"sv, // en
        "Elegir en el mapa"sv, // es
        "Choisir sur la carte"sv, // fr
        "Выбрать на карте"sv, // ru
        "Auf Karte wählen"sv, // de
        "Selecionar no mapa"sv, // pt
        "Scegli sulla mappa"sv, // it
        "Op kaart kiezen"sv, // nl
        "Velg på kartet"sv, // nb
        "Välj på kartan"sv, // sv
        "Valitse kartalta"sv, // fi
        "地図で選択"sv, // ja
        "지도에서 선택"sv, // ko
        "Wybierz na mapie"sv, // pl
        "Вибрати на карті"sv, // uk
        "Haritadan seç"sv, // tr
        "اختر على الخريطة"sv, // ar
        "Επιλογή στον χάρτη"sv, // el
        "在地图上选择"sv, // zh
        "انتخاب روی نقشه"sv, // fa
        "Изабери на карти"sv, // sr
        "Vybrat na mapě"sv, // cs
        "Alege pe hartă"sv, // ro
        "Kiválasztás a térképen"sv, // hu
    },
    {
        "Select vessel"sv, // en
        "Elegir barco"sv, // es
        "Choisir navire"sv, // fr
        "Выбор судна"sv, // ru
        "Schiff wählen"sv, // de
        "Escolher barco"sv, // pt
        "Scegli barca"sv, // it
        "Kies schip"sv, // nl
        "Velg fartøy"sv, // nb
        "Välj fartyg"sv, // sv
        "Valitse alus"sv, // fi
        "船舶選択"sv, // ja
        "선박 선택"sv, // ko
        "Wybierz statek"sv, // pl
        "Вибір судна"sv, // uk
        "Tekne seç"sv, // tr
        "اختر سفينة"sv, // ar
        "Επιλογή σκάφους"sv, // el
        "选择船舶"sv, // zh
        "انتخاب شناور"sv, // fa
        "Изабери брод"sv, // sr
        "Vybrat loď"sv, // cs
        "Alege nava"sv, // ro
        "Hajóválasztás"sv, // hu
    },
    {
        "Selected charts"sv, // en
        "Cartas seleccionadas"sv, // es
        "Cartes choisies"sv, // fr
        "Выбранные карты"sv, // ru
        "Gewählte Karten"sv, // de
        "Cartas selecionadas"sv, // pt
        "Carte selezionate"sv, // it
        "Gekozen kaarten"sv, // nl
        "Valgte kart"sv, // nb
        "Valda sjökort"sv, // sv
        "Valitut kartat"sv, // fi
        "選択した海図"sv, // ja
        "선택한 해도"sv, // ko
        "Wybrane mapy"sv, // pl
        "Вибрані карти"sv, // uk
        "Seçili haritalar"sv, // tr
        "الخرائط المحددة"sv, // ar
        "Επιλεγμένοι χάρτες"sv, // el
        "已选海图"sv, // zh
        "نقشه‌های انتخابی"sv, // fa
        "Изабране карте"sv, // sr
        "Vybrané mapy"sv, // cs
        "Hărți selectate"sv, // ro
        "Kiválasztott térképek"sv, // hu
    },
    {
        "Set up BBN Chartplotter for your boat."sv, // en
        "Configura BBN Chartplotter para tu barco."sv, // es
        "Configurez BBN Chartplotter pour votre bateau."sv, // fr
        "Настройте BBN Chartplotter для своего судна."sv, // ru
        "BBN Chartplotter für dein Boot einrichten."sv, // de
        "Configure o BBN Chartplotter para o seu barco."sv, // pt
        "Configura BBN Chartplotter per la tua barca."sv, // it
        "Stel BBN Chartplotter in voor uw boot."sv, // nl
        "Tilpass BBN Chartplotter til båten din."sv, // nb
        "Ställ in BBN Chartplotter för din båt."sv, // sv
        "Määritä BBN Chartplotter veneellesi."sv, // fi
        "船に合わせてBBN Chartplotterを設定します。"sv, // ja
        "선박에 맞게 BBN Chartplotter를 설정하세요."sv, // ko
        "Skonfiguruj BBN Chartplotter dla swojej łodzi."sv, // pl
        "Налаштуйте BBN Chartplotter для свого судна."sv, // uk
        "BBN Chartplotter’ı teknenize göre ayarlayın."sv, // tr
        "اضبط BBN Chartplotter لقاربك."sv, // ar
        "Ρυθμίστε το BBN Chartplotter για το σκάφος σας."sv, // el
        "为您的船只设置 BBN Chartplotter。"sv, // zh
        "BBN Chartplotter را برای قایق خود تنظیم کنید."sv, // fa
        "Подесите BBN Chartplotter за своје пловило."sv, // sr
        "Nastavte BBN Chartplotter pro svou loď."sv, // cs
        "Configurați BBN Chartplotter pentru barcă."sv, // ro
        "Állítsa be a BBN Chartplottert a hajójához."sv, // hu
    },
    {
        "Settings"sv, // en
        "Ajustes"sv, // es
        "Réglages"sv, // fr
        "Настройки"sv, // ru
        "Einstellungen"sv, // de
        "Definições"sv, // pt
        "Impostazioni"sv, // it
        "Instellingen"sv, // nl
        "Innstillinger"sv, // nb
        "Inställningar"sv, // sv
        "Asetukset"sv, // fi
        "設定"sv, // ja
        "설정"sv, // ko
        "Ustawienia"sv, // pl
        "Налаштування"sv, // uk
        "Ayarlar"sv, // tr
        "الإعدادات"sv, // ar
        "Ρυθμίσεις"sv, // el
        "设置"sv, // zh
        "تنظیمات"sv, // fa
        "Подешавања"sv, // sr
        "Nastavení"sv, // cs
        "Setări"sv, // ro
        "Beállítások"sv, // hu
    },
    {
        "Setup Wizard"sv, // en
        "Asistente de configuración"sv, // es
        "Assistant de configuration"sv, // fr
        "Мастер настройки"sv, // ru
        "Einrichtungsassistent"sv, // de
        "Assistente de configuração"sv, // pt
        "Configurazione guidata"sv, // it
        "Instelhulp"sv, // nl
        "Oppsettveiviser"sv, // nb
        "Inställningsguide"sv, // sv
        "Ohjattu asennus"sv, // fi
        "初期設定"sv, // ja
        "설정 마법사"sv, // ko
        "Kreator ustawień"sv, // pl
        "Майстер налаштування"sv, // uk
        "Kurulum sihirbazı"sv, // tr
        "معالج الإعداد"sv, // ar
        "Οδηγός ρύθμισης"sv, // el
        "设置向导"sv, // zh
        "راهنمای راه‌اندازی"sv, // fa
        "Водич за подешавање"sv, // sr
        "Průvodce nastavením"sv, // cs
        "Asistent de configurare"sv, // ro
        "Beállítási varázsló"sv, // hu
    },
    {
        "Shaded"sv, // en
        "Sombreado"sv, // es
        "Ombré"sv, // fr
        "С тенями"sv, // ru
        "Schattiert"sv, // de
        "Sombreado"sv, // pt
        "Ombreggiato"sv, // it
        "Schaduw"sv, // nl
        "Skyggelagt"sv, // nb
        "Skuggad"sv, // sv
        "Varjostettu"sv, // fi
        "陰影"sv, // ja
        "음영"sv, // ko
        "Cieniowanie"sv, // pl
        "З тінями"sv, // uk
        "Gölgeli"sv, // tr
        "مظلل"sv, // ar
        "Σκιασμένο"sv, // el
        "晕渲"sv, // zh
        "سایه‌دار"sv, // fa
        "Сенчено"sv, // sr
        "Stínovaný"sv, // cs
        "Umbrit"sv, // ro
        "Árnyékolt"sv, // hu
    },
    {
        "Shaded relief"sv, // en
        "Relieve sombreado"sv, // es
        "Relief ombré"sv, // fr
        "Теневой рельеф"sv, // ru
        "Schattiertes Relief"sv, // de
        "Relevo sombreado"sv, // pt
        "Rilievo ombreggiato"sv, // it
        "Schaduwreliëf"sv, // nl
        "Skyggerelieff"sv, // nb
        "Skuggrelief"sv, // sv
        "Varjostettu maasto"sv, // fi
        "陰影地形"sv, // ja
        "음영 지형"sv, // ko
        "Cieniowana rzeźba"sv, // pl
        "Тіньовий рельєф"sv, // uk
        "Gölgeli arazi"sv, // tr
        "تضاريس مظللة"sv, // ar
        "Σκιασμένο ανάγλυφο"sv, // el
        "晕渲地形"sv, // zh
        "ناهمواری سایه‌دار"sv, // fa
        "Сенчени рељеф"sv, // sr
        "Stínovaný reliéf"sv, // cs
        "Relief umbrit"sv, // ro
        "Árnyékolt domborzat"sv, // hu
    },
    {
        "Shading strength"sv, // en
        "Intensidad de sombra"sv, // es
        "Intensité des ombres"sv, // fr
        "Интенсивность теней"sv, // ru
        "Schattenstärke"sv, // de
        "Intensidade da sombra"sv, // pt
        "Intensità ombre"sv, // it
        "Schaduwsterkte"sv, // nl
        "Skyggestyrke"sv, // nb
        "Skuggstyrka"sv, // sv
        "Varjostuksen vahvuus"sv, // fi
        "陰影の強さ"sv, // ja
        "음영 강도"sv, // ko
        "Siła cieniowania"sv, // pl
        "Інтенсивність тіні"sv, // uk
        "Gölge gücü"sv, // tr
        "شدة الظل"sv, // ar
        "Ένταση σκιάς"sv, // el
        "阴影强度"sv, // zh
        "شدت سایه"sv, // fa
        "Јачина сенке"sv, // sr
        "Síla stínu"sv, // cs
        "Intensitate umbră"sv, // ro
        "Árnyék erőssége"sv, // hu
    },
    {
        "Show"sv, // en
        "Mostrar"sv, // es
        "Afficher"sv, // fr
        "Показать"sv, // ru
        "Zeigen"sv, // de
        "Mostrar"sv, // pt
        "Mostra"sv, // it
        "Tonen"sv, // nl
        "Vis"sv, // nb
        "Visa"sv, // sv
        "Näytä"sv, // fi
        "表示"sv, // ja
        "표시"sv, // ko
        "Pokaż"sv, // pl
        "Показати"sv, // uk
        "Göster"sv, // tr
        "إظهار"sv, // ar
        "Εμφάνιση"sv, // el
        "显示"sv, // zh
        "نمایش"sv, // fa
        "Прикажи"sv, // sr
        "Ukázat"sv, // cs
        "Arată"sv, // ro
        "Mutat"sv, // hu
    },
    {
        "Show all"sv, // en
        "Ver todo"sv, // es
        "Tout voir"sv, // fr
        "Все слои"sv, // ru
        "Alle zeigen"sv, // de
        "Ver tudo"sv, // pt
        "Mostra tutti"sv, // it
        "Toon alles"sv, // nl
        "Vis alle"sv, // nb
        "Visa alla"sv, // sv
        "Näytä kaikki"sv, // fi
        "すべて表示"sv, // ja
        "모두 표시"sv, // ko
        "Pokaż całość"sv, // pl
        "Показати всі"sv, // uk
        "Tümünü aç"sv, // tr
        "إظهار الكل"sv, // ar
        "Προβολή όλων"sv, // el
        "全部显示"sv, // zh
        "نمایش همه"sv, // fa
        "Прикажи све"sv, // sr
        "Ukázat vše"sv, // cs
        "Arată tot"sv, // ro
        "Mindet mutat"sv, // hu
    },
    {
        "Show hidden folders"sv, // en
        "Mostrar carpetas ocultas"sv, // es
        "Afficher les dossiers cachés"sv, // fr
        "Показать скрытые папки"sv, // ru
        "Versteckte Ordner zeigen"sv, // de
        "Mostrar pastas ocultas"sv, // pt
        "Mostra cartelle nascoste"sv, // it
        "Verborgen mappen tonen"sv, // nl
        "Vis skjulte mapper"sv, // nb
        "Visa dolda mappar"sv, // sv
        "Näytä piilokansiot"sv, // fi
        "隠しフォルダーを表示"sv, // ja
        "숨김 폴더 표시"sv, // ko
        "Pokaż ukryte foldery"sv, // pl
        "Показати приховані теки"sv, // uk
        "Gizli klasörleri göster"sv, // tr
        "إظهار المجلدات المخفية"sv, // ar
        "Εμφάνιση κρυφών φακέλων"sv, // el
        "显示隐藏文件夹"sv, // zh
        "نمایش پوشه‌های پنهان"sv, // fa
        "Прикажи скривене фасцикле"sv, // sr
        "Zobrazit skryté složky"sv, // cs
        "Arată dosarele ascunse"sv, // ro
        "Rejtett mappák megjelenítése"sv, // hu
    },
    {
        "Show issue"sv, // en
        "Ver problema"sv, // es
        "Voir alerte"sv, // fr
        "Показать"sv, // ru
        "Problem zeigen"sv, // de
        "Ver problema"sv, // pt
        "Mostra errore"sv, // it
        "Toon fout"sv, // nl
        "Vis feil"sv, // nb
        "Visa fel"sv, // sv
        "Näytä syy"sv, // fi
        "問題を表示"sv, // ja
        "문제 보기"sv, // ko
        "Pokaż błąd"sv, // pl
        "Показати"sv, // uk
        "Sorunu gör"sv, // tr
        "عرض المشكلة"sv, // ar
        "Προβολή"sv, // el
        "查看问题"sv, // zh
        "نمایش مشکل"sv, // fa
        "Прикажи"sv, // sr
        "Ukázat chybu"sv, // cs
        "Vezi problema"sv, // ro
        "Hiba helye"sv, // hu
    },
    {
        "Shown"sv, // en
        "Visible"sv, // es
        "Visible"sv, // fr
        "Виден"sv, // ru
        "Sichtbar"sv, // de
        "Visível"sv, // pt
        "Visibile"sv, // it
        "Zichtbaar"sv, // nl
        "Synlig"sv, // nb
        "Visas"sv, // sv
        "Näkyy"sv, // fi
        "表示"sv, // ja
        "표시"sv, // ko
        "Widoczna"sv, // pl
        "Видно"sv, // uk
        "Görünür"sv, // tr
        "ظاهرة"sv, // ar
        "Ορατό"sv, // el
        "显示"sv, // zh
        "نمایان"sv, // fa
        "Видљив"sv, // sr
        "Viditelná"sv, // cs
        "Vizibil"sv, // ro
        "Látható"sv, // hu
    },
    {
        "Simplified symbols. Go online and run:"sv, // en
        "Símbolos simplificados. Con conexión, ejecute:"sv, // es
        "Symboles simplifiés. En ligne, lancez :"sv, // fr
        "Упрощённые знаки. Подключитесь к сети и запустите:"sv, // ru
        "Vereinfachte Symbole. Online ausführen:"sv, // de
        "Símbolos simplificados. Com ligação, execute:"sv, // pt
        "Simboli semplificati. Online, eseguire:"sv, // it
        "Vereenvoudigde symbolen. Voer online uit:"sv, // nl
        "Forenklede symboler. Kjør med nettilgang:"sv, // nb
        "Förenklade symboler. Kör med nätanslutning:"sv, // sv
        "Yksinkertaistetut symbolit. Suorita verkossa:"sv, // fi
        "簡略記号です。オンラインで実行:"sv, // ja
        "간략 기호입니다. 온라인에서 실행:"sv, // ko
        "Uproszczone symbole. Online uruchom:"sv, // pl
        "Спрощені знаки. Підключіться до мережі й запустіть:"sv, // uk
        "Basitleştirilmiş semboller. Çevrimiçiyken çalıştırın:"sv, // tr
        "رموز مبسطة. اتصل بالإنترنت وشغّل:"sv, // ar
        "Απλοποιημένα σύμβολα. Με σύνδεση, εκτελέστε:"sv, // el
        "当前为简化符号。请联网运行："sv, // zh
        "نمادهای ساده‌شده. آنلاین شوید و اجرا کنید:"sv, // fa
        "Pojednostavljeni simboli. Na mreži pokrenite:"sv, // sr
        "Zjednodušené značky. Online spusťte:"sv, // cs
        "Simboluri simplificate. Online, rulați:"sv, // ro
        "Egyszerűsített jelek. Online futtassa:"sv, // hu
    },
    {
        "Skip to charts"sv, // en
        "Ir a las cartas"sv, // es
        "Voir les cartes"sv, // fr
        "К картам"sv, // ru
        "Direkt zu Karten"sv, // de
        "Ir para cartas"sv, // pt
        "Vai alle carte"sv, // it
        "Naar kaarten"sv, // nl
        "Til kart"sv, // nb
        "Till kartor"sv, // sv
        "Karttoihin"sv, // fi
        "海図へ"sv, // ja
        "해도로"sv, // ko
        "Do map"sv, // pl
        "До карт"sv, // uk
        "Haritalar"sv, // tr
        "إلى الخرائط"sv, // ar
        "Στους χάρτες"sv, // el
        "前往海图"sv, // zh
        "نقشه‌ها"sv, // fa
        "На карте"sv, // sr
        "Na mapy"sv, // cs
        "La hărți"sv, // ro
        "Térképek"sv, // hu
    },
    {
        "Some charts could not be loaded"sv, // en
        "Algunas cartas no se pudieron cargar"sv, // es
        "Certaines cartes n’ont pas pu être chargées"sv, // fr
        "Часть карт не загружена"sv, // ru
        "Einige Karten konnten nicht geladen werden"sv, // de
        "Algumas cartas não foram carregadas"sv, // pt
        "Alcune carte non sono state caricate"sv, // it
        "Enkele kaarten konden niet worden geladen"sv, // nl
        "Noen kart kunne ikke lastes"sv, // nb
        "Vissa sjökort kunde inte läsas in"sv, // sv
        "Osa kartoista jäi lataamatta"sv, // fi
        "一部の海図を読み込めません"sv, // ja
        "일부 해도를 불러올 수 없음"sv, // ko
        "Nie załadowano części map"sv, // pl
        "Частину карт не завантажено"sv, // uk
        "Bazı haritalar yüklenemedi"sv, // tr
        "تعذر تحميل بعض الخرائط"sv, // ar
        "Μερικοί χάρτες δεν φορτώθηκαν"sv, // el
        "部分海图加载失败"sv, // zh
        "برخی نقشه‌ها بارگذاری نشدند"sv, // fa
        "Неке карте нису учитане"sv, // sr
        "Některé mapy se nenačetly"sv, // cs
        "Unele hărți nu s-au încărcat"sv, // ro
        "Néhány térkép nem tölthető be"sv, // hu
    },
    {
        "Sounding units"sv, // en
        "Unidades de sonda"sv, // es
        "Unités de sonde"sv, // fr
        "Единицы глубин"sv, // ru
        "Tiefeneinheiten"sv, // de
        "Unidades de sondagem"sv, // pt
        "Unità scandagli"sv, // it
        "Diepte-eenheden"sv, // nl
        "Dybdeenheter"sv, // nb
        "Djupenheter"sv, // sv
        "Syvyysyksiköt"sv, // fi
        "水深単位"sv, // ja
        "수심 단위"sv, // ko
        "Jednostki głębokości"sv, // pl
        "Одиниці глибин"sv, // uk
        "Derinlik birimleri"sv, // tr
        "وحدات العمق"sv, // ar
        "Μονάδες βάθους"sv, // el
        "水深单位"sv, // zh
        "واحدهای عمق"sv, // fa
        "Јединице дубине"sv, // sr
        "Jednotky hloubky"sv, // cs
        "Unități de adâncime"sv, // ro
        "Mélységegységek"sv, // hu
    },
    {
        "South America"sv, // en
        "Sudamérica"sv, // es
        "Amérique du Sud"sv, // fr
        "Южная Америка"sv, // ru
        "Südamerika"sv, // de
        "América do Sul"sv, // pt
        "America del Sud"sv, // it
        "Zuid-Amerika"sv, // nl
        "Sør-Amerika"sv, // nb
        "Sydamerika"sv, // sv
        "Etelä-Amerikka"sv, // fi
        "南米"sv, // ja
        "남아메리카"sv, // ko
        "Ameryka Południowa"sv, // pl
        "Південна Америка"sv, // uk
        "Güney Amerika"sv, // tr
        "أمريكا الجنوبية"sv, // ar
        "Νότια Αμερική"sv, // el
        "南美洲"sv, // zh
        "آمریکای جنوبی"sv, // fa
        "Јужна Америка"sv, // sr
        "Jižní Amerika"sv, // cs
        "America de Sud"sv, // ro
        "Dél-Amerika"sv, // hu
    },
    {
        "Space"sv, // en
        "Espacio"sv, // es
        "Espace"sv, // fr
        "Пробел"sv, // ru
        "Leerzeichen"sv, // de
        "Espaço"sv, // pt
        "Spazio"sv, // it
        "Spatie"sv, // nl
        "Mellomrom"sv, // nb
        "Mellanslag"sv, // sv
        "Väli"sv, // fi
        "空白"sv, // ja
        "공백"sv, // ko
        "Spacja"sv, // pl
        "Пробіл"sv, // uk
        "Boşluk"sv, // tr
        "مسافة"sv, // ar
        "Κενό"sv, // el
        "空格"sv, // zh
        "فاصله"sv, // fa
        "Размак"sv, // sr
        "Mezera"sv, // cs
        "Spațiu"sv, // ro
        "Szóköz"sv, // hu
    },
    {
        "Speed"sv, // en
        "Velocidad"sv, // es
        "Vitesse"sv, // fr
        "Скорость"sv, // ru
        "Geschwindigkeit"sv, // de
        "Velocidade"sv, // pt
        "Velocità"sv, // it
        "Snelheid"sv, // nl
        "Fart"sv, // nb
        "Fart"sv, // sv
        "Nopeus"sv, // fi
        "速度"sv, // ja
        "속도"sv, // ko
        "Prędkość"sv, // pl
        "Швидкість"sv, // uk
        "Hız"sv, // tr
        "السرعة"sv, // ar
        "Ταχύτητα"sv, // el
        "速度"sv, // zh
        "سرعت"sv, // fa
        "Брзина"sv, // sr
        "Rychlost"sv, // cs
        "Viteză"sv, // ro
        "Sebesség"sv, // hu
    },
    {
        "Split"sv, // en
        "Dividir"sv, // es
        "Scinder"sv, // fr
        "Разделить"sv, // ru
        "Teilen"sv, // de
        "Dividir"sv, // pt
        "Dividi"sv, // it
        "Splits"sv, // nl
        "Del"sv, // nb
        "Dela"sv, // sv
        "Jaa"sv, // fi
        "分割"sv, // ja
        "분할"sv, // ko
        "Podziel"sv, // pl
        "Розділити"sv, // uk
        "Böl"sv, // tr
        "تقسيم"sv, // ar
        "Διαίρεση"sv, // el
        "拆分"sv, // zh
        "تقسیم"sv, // fa
        "Подели"sv, // sr
        "Rozdělit"sv, // cs
        "Împarte"sv, // ro
        "Felosztás"sv, // hu
    },
    {
        "Squat"sv, // en
        "Asiento"sv, // es
        "Surimmersion"sv, // fr
        "Просадка"sv, // ru
        "Absunk"sv, // de
        "Afundamento"sv, // pt
        "Squat"sv, // it
        "Inzinking"sv, // nl
        "Nedsynking"sv, // nb
        "Nedsänkning"sv, // sv
        "Painuma"sv, // fi
        "船体沈下"sv, // ja
        "선체 침하"sv, // ko
        "Osiadanie"sv, // pl
        "Просідання"sv, // uk
        "Çökme"sv, // tr
        "هبوط"sv, // ar
        "Βύθιση"sv, // el
        "船体下沉"sv, // zh
        "نشست"sv, // fa
        "Уроњавање"sv, // sr
        "Ponoření"sv, // cs
        "Afundare"sv, // ro
        "Süllyedés"sv, // hu
    },
    {
        "Standard"sv, // en
        "Estándar"sv, // es
        "Standard"sv, // fr
        "Стандартная"sv, // ru
        "Standard"sv, // de
        "Padrão"sv, // pt
        "Standard"sv, // it
        "Standaard"sv, // nl
        "Standard"sv, // nb
        "Standard"sv, // sv
        "Vakio"sv, // fi
        "標準"sv, // ja
        "표준"sv, // ko
        "Standardowa"sv, // pl
        "Стандартна"sv, // uk
        "Standart"sv, // tr
        "قياسية"sv, // ar
        "Τυπική"sv, // el
        "标准"sv, // zh
        "استاندارد"sv, // fa
        "Стандардна"sv, // sr
        "Standardní"sv, // cs
        "Standard"sv, // ro
        "Szokásos"sv, // hu
    },
    {
        "Standard nautical chart"sv, // en
        "Carta náutica estándar"sv, // es
        "Carte marine standard"sv, // fr
        "Стандартная морская карта"sv, // ru
        "Standardseekarte"sv, // de
        "Carta náutica padrão"sv, // pt
        "Carta nautica standard"sv, // it
        "Standaard zeekaart"sv, // nl
        "Standard sjøkart"sv, // nb
        "Standardsjökort"sv, // sv
        "Tavallinen merikartta"sv, // fi
        "標準海図"sv, // ja
        "표준 해도"sv, // ko
        "Standardowa mapa morska"sv, // pl
        "Стандартна морська карта"sv, // uk
        "Standart deniz haritası"sv, // tr
        "خريطة بحرية قياسية"sv, // ar
        "Τυπικός ναυτικός χάρτης"sv, // el
        "标准海图"sv, // zh
        "نقشه دریایی استاندارد"sv, // fa
        "Стандардна поморска карта"sv, // sr
        "Standardní námořní mapa"sv, // cs
        "Hartă nautică standard"sv, // ro
        "Normál tengeri térkép"sv, // hu
    },
    {
        "Starboard"sv, // en
        "Estribor"sv, // es
        "Tribord"sv, // fr
        "Правый борт"sv, // ru
        "Steuerbord"sv, // de
        "Estibordo"sv, // pt
        "Dritta"sv, // it
        "Stuurboord"sv, // nl
        "Styrbord"sv, // nb
        "Styrbord"sv, // sv
        "Tyyrpuuri"sv, // fi
        "右舷"sv, // ja
        "우현"sv, // ko
        "Prawa burta"sv, // pl
        "Правий борт"sv, // uk
        "Sancak"sv, // tr
        "الميمنة"sv, // ar
        "Δεξιά"sv, // el
        "右舷"sv, // zh
        "سمت راست"sv, // fa
        "Десни бок"sv, // sr
        "Pravobok"sv, // cs
        "Tribord"sv, // ro
        "Jobb oldal"sv, // hu
    },
    {
        "Start Chartplotter"sv, // en
        "Iniciar Chartplotter"sv, // es
        "Démarrer"sv, // fr
        "Запустить"sv, // ru
        "Chartplotter starten"sv, // de
        "Iniciar"sv, // pt
        "Avvia"sv, // it
        "Starten"sv, // nl
        "Start"sv, // nb
        "Starta"sv, // sv
        "Käynnistä"sv, // fi
        "開始"sv, // ja
        "시작"sv, // ko
        "Uruchom"sv, // pl
        "Запустити"sv, // uk
        "Başlat"sv, // tr
        "بدء التشغيل"sv, // ar
        "Έναρξη"sv, // el
        "启动"sv, // zh
        "شروع"sv, // fa
        "Покрени"sv, // sr
        "Spustit"sv, // cs
        "Pornește"sv, // ro
        "Indítás"sv, // hu
    },
    {
        "Start guidance"sv, // en
        "Iniciar guía"sv, // es
        "Démarrer"sv, // fr
        "Начать"sv, // ru
        "Starten"sv, // de
        "Iniciar guia"sv, // pt
        "Avvia guida"sv, // it
        "Start gids"sv, // nl
        "Start los"sv, // nb
        "Starta"sv, // sv
        "Aloita"sv, // fi
        "案内開始"sv, // ja
        "안내 시작"sv, // ko
        "Rozpocznij"sv, // pl
        "Почати"sv, // uk
        "Başlat"sv, // tr
        "بدء الإرشاد"sv, // ar
        "Έναρξη"sv, // el
        "开始导航"sv, // zh
        "شروع راهبری"sv, // fa
        "Покрени"sv, // sr
        "Zahájit"sv, // cs
        "Pornește"sv, // ro
        "Indítás"sv, // hu
    },
    {
        "Starting view"sv, // en
        "Vista inicial"sv, // es
        "Vue de départ"sv, // fr
        "Начальный вид"sv, // ru
        "Startansicht"sv, // de
        "Vista inicial"sv, // pt
        "Vista iniziale"sv, // it
        "Beginweergave"sv, // nl
        "Startvisning"sv, // nb
        "Startvy"sv, // sv
        "Aloitusnäkymä"sv, // fi
        "初期表示"sv, // ja
        "시작 화면"sv, // ko
        "Widok początkowy"sv, // pl
        "Початковий вигляд"sv, // uk
        "Başlangıç görünümü"sv, // tr
        "العرض الأولي"sv, // ar
        "Αρχική προβολή"sv, // el
        "初始视图"sv, // zh
        "نمای آغازین"sv, // fa
        "Почетни приказ"sv, // sr
        "Výchozí pohled"sv, // cs
        "Vedere inițială"sv, // ro
        "Kezdő nézet"sv, // hu
    },
    {
        "Starts automatically"sv, // en
        "Inicio automático"sv, // es
        "Démarrage automatique"sv, // fr
        "Автозапуск"sv, // ru
        "Startet automatisch"sv, // de
        "Início automático"sv, // pt
        "Avvio automatico"sv, // it
        "Start automatisch"sv, // nl
        "Starter automatisk"sv, // nb
        "Startar automatiskt"sv, // sv
        "Alkaa automaattisesti"sv, // fi
        "自動で開始します"sv, // ja
        "자동으로 시작"sv, // ko
        "Start automatyczny"sv, // pl
        "Автоматичний запуск"sv, // uk
        "Otomatik başlar"sv, // tr
        "يبدأ تلقائيًا"sv, // ar
        "Αυτόματη έναρξη"sv, // el
        "将自动开始"sv, // zh
        "شروع خودکار"sv, // fa
        "Аутоматски почетак"sv, // sr
        "Spustí se automaticky"sv, // cs
        "Pornire automată"sv, // ro
        "Automatikusan indul"sv, // hu
    },
    {
        "Stations pending"sv, // en
        "Estaciones pendientes"sv, // es
        "Stations en attente"sv, // fr
        "Ожидание станций"sv, // ru
        "Stationen ausstehend"sv, // de
        "Estações pendentes"sv, // pt
        "Stazioni in attesa"sv, // it
        "Stations in afwachting"sv, // nl
        "Venter på stasjoner"sv, // nb
        "Väntar på stationer"sv, // sv
        "Odotetaan asemia"sv, // fi
        "観測所待機中"sv, // ja
        "관측소 대기 중"sv, // ko
        "Oczekiwanie na stacje"sv, // pl
        "Очікування станцій"sv, // uk
        "İstasyonlar bekleniyor"sv, // tr
        "انتظار المحطات"sv, // ar
        "Αναμονή σταθμών"sv, // el
        "等待站点"sv, // zh
        "در انتظار ایستگاه‌ها"sv, // fa
        "Чекање станица"sv, // sr
        "Čekání na stanice"sv, // cs
        "Stații în așteptare"sv, // ro
        "Várakozás állomásokra"sv, // hu
    },
    {
        "Status"sv, // en
        "Estado"sv, // es
        "État"sv, // fr
        "Состояние"sv, // ru
        "Status"sv, // de
        "Estado"sv, // pt
        "Stato"sv, // it
        "Status"sv, // nl
        "Status"sv, // nb
        "Status"sv, // sv
        "Tila"sv, // fi
        "状態"sv, // ja
        "상태"sv, // ko
        "Stan"sv, // pl
        "Стан"sv, // uk
        "Durum"sv, // tr
        "الحالة"sv, // ar
        "Κατάσταση"sv, // el
        "状态"sv, // zh
        "وضعیت"sv, // fa
        "Стање"sv, // sr
        "Stav"sv, // cs
        "Stare"sv, // ro
        "Állapot"sv, // hu
    },
    {
        "Status bar"sv, // en
        "Barra de estado"sv, // es
        "Barre d’état"sv, // fr
        "Строка состояния"sv, // ru
        "Statusleiste"sv, // de
        "Barra de estado"sv, // pt
        "Barra di stato"sv, // it
        "Statusbalk"sv, // nl
        "Statuslinje"sv, // nb
        "Statusrad"sv, // sv
        "Tilarivi"sv, // fi
        "ステータスバー"sv, // ja
        "상태 표시줄"sv, // ko
        "Pasek stanu"sv, // pl
        "Рядок стану"sv, // uk
        "Durum çubuğu"sv, // tr
        "شريط الحالة"sv, // ar
        "Γραμμή κατάστασης"sv, // el
        "状态栏"sv, // zh
        "نوار وضعیت"sv, // fa
        "Статусна трака"sv, // sr
        "Stavový řádek"sv, // cs
        "Bară de stare"sv, // ro
        "Állapotsor"sv, // hu
    },
    {
        "Stern"sv, // en
        "Popa"sv, // es
        "Poupe"sv, // fr
        "Корма"sv, // ru
        "Heck"sv, // de
        "Popa"sv, // pt
        "Poppa"sv, // it
        "Hek"sv, // nl
        "Hekk"sv, // nb
        "Akter"sv, // sv
        "Perä"sv, // fi
        "船尾"sv, // ja
        "선미"sv, // ko
        "Rufa"sv, // pl
        "Корма"sv, // uk
        "Kıç"sv, // tr
        "مؤخرة"sv, // ar
        "Πρύμνη"sv, // el
        "船尾"sv, // zh
        "پاشنه"sv, // fa
        "Крма"sv, // sr
        "Záď"sv, // cs
        "Pupa"sv, // ro
        "Tat"sv, // hu
    },
    {
        "Stop"sv, // en
        "Detener"sv, // es
        "Arrêter"sv, // fr
        "Стоп"sv, // ru
        "Stopp"sv, // de
        "Parar"sv, // pt
        "Ferma"sv, // it
        "Stop"sv, // nl
        "Stopp"sv, // nb
        "Stopp"sv, // sv
        "Pysäytä"sv, // fi
        "停止"sv, // ja
        "정지"sv, // ko
        "Zatrzymaj"sv, // pl
        "Стоп"sv, // uk
        "Durdur"sv, // tr
        "إيقاف"sv, // ar
        "Στάση"sv, // el
        "停止"sv, // zh
        "توقف"sv, // fa
        "Стани"sv, // sr
        "Zastavit"sv, // cs
        "Oprește"sv, // ro
        "Leállítás"sv, // hu
    },
    {
        "Stop active guidance first"sv, // en
        "Detenga primero la navegación"sv, // es
        "Arrêtez d’abord le guidage"sv, // fr
        "Сначала остановите навигацию"sv, // ru
        "Zuerst Zielführung beenden"sv, // de
        "Pare a navegação primeiro"sv, // pt
        "Prima interrompi la guida"sv, // it
        "Stop eerst de navigatie"sv, // nl
        "Stopp veiledningen først"sv, // nb
        "Avsluta vägledningen först"sv, // sv
        "Lopeta opastus ensin"sv, // fi
        "先に案内を停止"sv, // ja
        "먼저 안내 종료"sv, // ko
        "Najpierw zakończ prowadzenie"sv, // pl
        "Спершу зупиніть навігацію"sv, // uk
        "Önce yönlendirmeyi durdurun"sv, // tr
        "أوقف التوجيه أولاً"sv, // ar
        "Πρώτα διακόψτε την καθοδήγηση"sv, // el
        "请先停止导航"sv, // zh
        "ابتدا هدایت را متوقف کنید"sv, // fa
        "Прво зауставите навођење"sv, // sr
        "Nejprve zastavte navigaci"sv, // cs
        "Opriți mai întâi ghidarea"sv, // ro
        "Először állítsa le a navigációt"sv, // hu
    },
    {
        "Stop and go back"sv, // en
        "Detener y volver"sv, // es
        "Arrêter et revenir"sv, // fr
        "Остановить и вернуться"sv, // ru
        "Stoppen und zurück"sv, // de
        "Parar e voltar"sv, // pt
        "Interrompi e torna"sv, // it
        "Stoppen en terug"sv, // nl
        "Stopp og gå tilbake"sv, // nb
        "Stoppa och gå tillbaka"sv, // sv
        "Pysäytä ja palaa"sv, // fi
        "中止して戻る"sv, // ja
        "중지하고 돌아가기"sv, // ko
        "Zatrzymaj i wróć"sv, // pl
        "Зупинити й повернутися"sv, // uk
        "Durdur ve geri dön"sv, // tr
        "إيقاف والعودة"sv, // ar
        "Διακοπή και επιστροφή"sv, // el
        "停止并返回"sv, // zh
        "توقف و بازگشت"sv, // fa
        "Заустави и врати се"sv, // sr
        "Zastavit a vrátit se"sv, // cs
        "Oprește și revino"sv, // ro
        "Leállítás és visszalépés"sv, // hu
    },
    {
        "Stop installation?"sv, // en
        "¿Detener la instalación?"sv, // es
        "Arrêter l’installation ?"sv, // fr
        "Остановить установку?"sv, // ru
        "Installation stoppen?"sv, // de
        "Parar a instalação?"sv, // pt
        "Interrompere l’installazione?"sv, // it
        "Installatie stoppen?"sv, // nl
        "Stoppe installasjonen?"sv, // nb
        "Stoppa installationen?"sv, // sv
        "Keskeytetäänkö asennus?"sv, // fi
        "インストールを中止しますか？"sv, // ja
        "설치를 중지할까요?"sv, // ko
        "Przerwać instalację?"sv, // pl
        "Зупинити встановлення?"sv, // uk
        "Kurulum durdurulsun mu?"sv, // tr
        "إيقاف التثبيت؟"sv, // ar
        "Διακοπή εγκατάστασης;"sv, // el
        "停止安装？"sv, // zh
        "نصب متوقف شود؟"sv, // fa
        "Зауставити инсталацију?"sv, // sr
        "Zastavit instalaci?"sv, // cs
        "Opriți instalarea?"sv, // ro
        "Leállítja a telepítést?"sv, // hu
    },
    {
        "Stopped"sv, // en
        "Detenido"sv, // es
        "Arrêté"sv, // fr
        "Остановлено"sv, // ru
        "Gestoppt"sv, // de
        "Parado"sv, // pt
        "Interrotto"sv, // it
        "Gestopt"sv, // nl
        "Stoppet"sv, // nb
        "Stoppad"sv, // sv
        "Pysäytetty"sv, // fi
        "停止しました"sv, // ja
        "중지됨"sv, // ko
        "Zatrzymano"sv, // pl
        "Зупинено"sv, // uk
        "Durduruldu"sv, // tr
        "متوقف"sv, // ar
        "Διακόπηκε"sv, // el
        "已停止"sv, // zh
        "متوقف شد"sv, // fa
        "Заустављено"sv, // sr
        "Zastaveno"sv, // cs
        "Oprit"sv, // ro
        "Leállítva"sv, // hu
    },
    {
        "Stopping…"sv, // en
        "Deteniendo…"sv, // es
        "Arrêt en cours…"sv, // fr
        "Остановка…"sv, // ru
        "Wird gestoppt…"sv, // de
        "A parar…"sv, // pt
        "Arresto…"sv, // it
        "Stoppen…"sv, // nl
        "Stopper…"sv, // nb
        "Stoppar…"sv, // sv
        "Pysäytetään…"sv, // fi
        "停止中…"sv, // ja
        "중지 중…"sv, // ko
        "Zatrzymywanie…"sv, // pl
        "Зупинка…"sv, // uk
        "Durduruluyor…"sv, // tr
        "جارٍ الإيقاف…"sv, // ar
        "Διακοπή…"sv, // el
        "正在停止…"sv, // zh
        "در حال توقف…"sv, // fa
        "Заустављање…"sv, // sr
        "Zastavování…"sv, // cs
        "Se oprește…"sv, // ro
        "Leállítás…"sv, // hu
    },
    {
        "Storage"sv, // en
        "Almacenamiento"sv, // es
        "Stockage"sv, // fr
        "Хранилище"sv, // ru
        "Speicher"sv, // de
        "Armazenamento"sv, // pt
        "Archiviazione"sv, // it
        "Opslag"sv, // nl
        "Lagring"sv, // nb
        "Lagring"sv, // sv
        "Tallennustila"sv, // fi
        "保存先"sv, // ja
        "저장소"sv, // ko
        "Pamięć"sv, // pl
        "Сховище"sv, // uk
        "Depolama"sv, // tr
        "التخزين"sv, // ar
        "Αποθήκευση"sv, // el
        "存储"sv, // zh
        "فضای ذخیره‌سازی"sv, // fa
        "Меморија"sv, // sr
        "Úložiště"sv, // cs
        "Stocare"sv, // ro
        "Tárhely"sv, // hu
    },
    {
        "Storage full. Free space or choose another drive."sv, // en
        "Disco lleno. Libera espacio o cambia de disco."sv, // es
        "Disque plein. Libérez de l’espace ou changez de disque."sv, // fr
        "Диск заполнен. Освободите место или смените диск."sv, // ru
        "Speicher voll. Platz schaffen."sv, // de
        "Disco cheio. Libere espaço ou troque de disco."sv, // pt
        "Disco pieno. Libera spazio o cambia disco."sv, // it
        "Schijf vol. Maak ruimte vrij of kies een andere schijf."sv, // nl
        "Disken er full. Frigjør plass eller bytt disk."sv, // nb
        "Disken är full. Frigör utrymme eller byt disk."sv, // sv
        "Asema täynnä. Vapauta tilaa tai vaihda asemaa."sv, // fi
        "空き容量を増やすか保存先を変更してください。"sv, // ja
        "디스크가 찼습니다. 공간을 확보하거나 드라이브를 바꾸세요."sv, // ko
        "Dysk pełny. Zwolnij miejsce lub zmień dysk."sv, // pl
        "Диск заповнено. Звільніть місце або змініть диск."sv, // uk
        "Disk dolu. Yer açın veya diski değiştirin."sv, // tr
        "القرص ممتلئ. أفرغ مساحة أو غيّر القرص."sv, // ar
        "Γεμάτος δίσκος. Ελευθερώστε χώρο ή αλλάξτε δίσκο."sv, // el
        "磁盘已满。请释放空间或更换磁盘。"sv, // zh
        "دیسک پر است. فضا آزاد کنید یا دیسک را عوض کنید."sv, // fa
        "Диск је пун. Ослободите место или промените диск."sv, // sr
        "Disk je plný. Uvolněte místo nebo zvolte jiný disk."sv, // cs
        "Discul este plin. Eliberați spațiu sau schimbați discul."sv, // ro
        "Megtelt a lemez. Szabadítson fel helyet vagy váltson meghajtót."sv, // hu
    },
    {
        "Symbol"sv, // en
        "Símbolo"sv, // es
        "Symbole"sv, // fr
        "Символ"sv, // ru
        "Symbol"sv, // de
        "Símbolo"sv, // pt
        "Simbolo"sv, // it
        "Symbool"sv, // nl
        "Symbol"sv, // nb
        "Symbol"sv, // sv
        "Merkki"sv, // fi
        "記号"sv, // ja
        "기호"sv, // ko
        "Symbol"sv, // pl
        "Символ"sv, // uk
        "Simge"sv, // tr
        "الرمز"sv, // ar
        "Σύμβολο"sv, // el
        "符号"sv, // zh
        "نماد"sv, // fa
        "Симбол"sv, // sr
        "Symbol"sv, // cs
        "Simbol"sv, // ro
        "Jel"sv, // hu
    },
    {
        "System"sv, // en
        "Sistema"sv, // es
        "Système"sv, // fr
        "Системный"sv, // ru
        "System"sv, // de
        "Sistema"sv, // pt
        "Sistema"sv, // it
        "Systeem"sv, // nl
        "System"sv, // nb
        "System"sv, // sv
        "Järjestelmä"sv, // fi
        "システム"sv, // ja
        "시스템"sv, // ko
        "Systemowy"sv, // pl
        "Системна"sv, // uk
        "Sistem"sv, // tr
        "النظام"sv, // ar
        "Σύστημα"sv, // el
        "系统默认"sv, // zh
        "سیستم"sv, // fa
        "Системски"sv, // sr
        "Systémový"sv, // cs
        "Sistem"sv, // ro
        "Rendszer"sv, // hu
    },
    {
        "Tap a region to filter charts"sv, // en
        "Toca una región para ver sus cartas"sv, // es
        "Touchez une zone pour filtrer"sv, // fr
        "Нажмите на район для отбора карт"sv, // ru
        "Zum Filtern Region antippen"sv, // de
        "Toque numa região para filtrar"sv, // pt
        "Tocca una zona per filtrare"sv, // it
        "Tik op een gebied om te filteren"sv, // nl
        "Trykk på et område for å filtrere"sv, // nb
        "Tryck på ett område för att filtrera"sv, // sv
        "Rajaa karttoja napauttamalla aluetta"sv, // fi
        "海域をタップして海図を絞り込む"sv, // ja
        "해역을 눌러 해도 필터링"sv, // ko
        "Dotknij obszaru, aby filtrować"sv, // pl
        "Натисніть район для відбору карт"sv, // uk
        "Süzmek için bölgeye dokunun"sv, // tr
        "اضغط على منطقة لتصفية الخرائط"sv, // ar
        "Πατήστε περιοχή για φιλτράρισμα"sv, // el
        "轻触区域筛选海图"sv, // zh
        "برای فیلتر کردن، منطقه را لمس کنید"sv, // fa
        "Додирни подручје за избор карата"sv, // sr
        "Klepnutím na oblast filtrujete mapy"sv, // cs
        "Atinge o regiune pentru filtrare"sv, // ro
        "Szűréshez koppintson egy területre"sv, // hu
    },
    {
        "Tap the chart"sv, // en
        "Toque la carta"sv, // es
        "Touchez la carte"sv, // fr
        "Коснитесь карты"sv, // ru
        "Karte antippen"sv, // de
        "Toque na carta"sv, // pt
        "Tocca la carta"sv, // it
        "Tik op de kaart"sv, // nl
        "Trykk på kartet"sv, // nb
        "Tryck på sjökortet"sv, // sv
        "Napauta karttaa"sv, // fi
        "海図をタップ"sv, // ja
        "해도를 누르세요"sv, // ko
        "Dotknij mapy"sv, // pl
        "Торкніться карти"sv, // uk
        "Haritaya dokunun"sv, // tr
        "المس الخريطة"sv, // ar
        "Πατήστε τον χάρτη"sv, // el
        "点按海图"sv, // zh
        "نقشه را لمس کنید"sv, // fa
        "Додирните карту"sv, // sr
        "Klepněte na mapu"sv, // cs
        "Atingeți harta"sv, // ro
        "Koppintson a térképre"sv, // hu
    },
    {
        "Tap the chart to set the mark"sv, // en
        "Toque la carta para situar la marca"sv, // es
        "Touchez la carte pour placer la marque"sv, // fr
        "Коснитесь карты, чтобы поставить метку"sv, // ru
        "Karte antippen, um die Marke zu setzen"sv, // de
        "Toque na carta para colocar a marca"sv, // pt
        "Tocca la carta per mettere il segno"sv, // it
        "Tik op de kaart om te markeren"sv, // nl
        "Trykk på kartet for å sette merket"sv, // nb
        "Tryck på sjökortet för att sätta märket"sv, // sv
        "Aseta merkki napauttamalla karttaa"sv, // fi
        "海図をタップしてマークを置く"sv, // ja
        "해도를 눌러 위치를 표시하세요"sv, // ko
        "Dotknij mapy, aby ustawić znak"sv, // pl
        "Торкніться карти, щоб поставити мітку"sv, // uk
        "İşaret koymak için haritaya dokunun"sv, // tr
        "المس الخريطة لوضع العلامة"sv, // ar
        "Πατήστε τον χάρτη για το σημείο"sv, // el
        "点按海图设置标记"sv, // zh
        "برای گذاشتن نشانه نقشه را لمس کنید"sv, // fa
        "Додирните карту да поставите ознаку"sv, // sr
        "Klepnutím na mapu umístěte značku"sv, // cs
        "Atingeți harta pentru a pune marcajul"sv, // ro
        "Koppintson a térképre a jelöléshez"sv, // hu
    },
    {
        "Temperature"sv, // en
        "Temperatura"sv, // es
        "Température"sv, // fr
        "Температура"sv, // ru
        "Temperatur"sv, // de
        "Temperatura"sv, // pt
        "Temperatura"sv, // it
        "Temperatuur"sv, // nl
        "Temperatur"sv, // nb
        "Temperatur"sv, // sv
        "Lämpötila"sv, // fi
        "温度"sv, // ja
        "온도"sv, // ko
        "Temperatura"sv, // pl
        "Температура"sv, // uk
        "Sıcaklık"sv, // tr
        "الحرارة"sv, // ar
        "Θερμοκρασία"sv, // el
        "温度"sv, // zh
        "دما"sv, // fa
        "Температура"sv, // sr
        "Teplota"sv, // cs
        "Temperatură"sv, // ro
        "Hőmérséklet"sv, // hu
    },
    {
        "Terrain follows tilt"sv, // en
        "Relieve según inclinación"sv, // es
        "Relief selon inclinaison"sv, // fr
        "Рельеф по наклону"sv, // ru
        "Relief nach Neigung"sv, // de
        "Relevo conforme inclinação"sv, // pt
        "Rilievo secondo inclinazione"sv, // it
        "Reliëf volgt helling"sv, // nl
        "Terreng følger helling"sv, // nb
        "Terräng följer lutning"sv, // sv
        "Maasto seuraa kallistusta"sv, // fi
        "傾斜に応じた地形"sv, // ja
        "기울기에 따른 지형"sv, // ko
        "Teren według nachylenia"sv, // pl
        "Рельєф за нахилом"sv, // uk
        "Eğime göre arazi"sv, // tr
        "التضاريس حسب الميل"sv, // ar
        "Ανάγλυφο κατά κλίση"sv, // el
        "地形随倾角变化"sv, // zh
        "ناهمواری تابع شیب"sv, // fa
        "Рељеф прати нагиб"sv, // sr
        "Terén podle sklonu"sv, // cs
        "Relief după înclinare"sv, // ro
        "Dőlésfüggő domborzat"sv, // hu
    },
    {
        "Terrain grid spacing"sv, // en
        "Paso de malla"sv, // es
        "Pas de grille"sv, // fr
        "Шаг сетки"sv, // ru
        "Gitterabstand"sv, // de
        "Passo da grade"sv, // pt
        "Passo griglia"sv, // it
        "Rasterafstand"sv, // nl
        "Rutenettavstand"sv, // nb
        "Rutavstånd"sv, // sv
        "Ruudukon väli"sv, // fi
        "格子間隔"sv, // ja
        "격자 간격"sv, // ko
        "Odstęp siatki"sv, // pl
        "Крок сітки"sv, // uk
        "Izgara aralığı"sv, // tr
        "تباعد الشبكة"sv, // ar
        "Βήμα πλέγματος"sv, // el
        "网格间距"sv, // zh
        "فاصله شبکه"sv, // fa
        "Размак мреже"sv, // sr
        "Rozteč mřížky"sv, // cs
        "Pas grilă"sv, // ro
        "Rácsköz"sv, // hu
    },
    {
        "Terrain opacity"sv, // en
        "Opacidad del terreno"sv, // es
        "Opacité du relief"sv, // fr
        "Непрозрачность"sv, // ru
        "Deckkraft"sv, // de
        "Opacidade do relevo"sv, // pt
        "Opacità terreno"sv, // it
        "Dekking terrein"sv, // nl
        "Terrengdekkevne"sv, // nb
        "Opacitet"sv, // sv
        "Peittävyys"sv, // fi
        "地形の不透明度"sv, // ja
        "지형 불투명도"sv, // ko
        "Krycie terenu"sv, // pl
        "Непрозорість"sv, // uk
        "Arazi opaklığı"sv, // tr
        "عتامة التضاريس"sv, // ar
        "Αδιαφάνεια"sv, // el
        "地形不透明度"sv, // zh
        "کدری زمین"sv, // fa
        "Непрозирност"sv, // sr
        "Krytí terénu"sv, // cs
        "Opacitate teren"sv, // ro
        "Fedettség"sv, // hu
    },
    {
        "Tide stations"sv, // en
        "Estaciones de marea"sv, // es
        "Stations de marée"sv, // fr
        "Посты приливов"sv, // ru
        "Gezeitenstationen"sv, // de
        "Estações de maré"sv, // pt
        "Stazioni di marea"sv, // it
        "Getijdenstations"sv, // nl
        "Tidevannsstasjoner"sv, // nb
        "Tidvattenstationer"sv, // sv
        "Vuorovesiasemat"sv, // fi
        "潮汐観測所"sv, // ja
        "조석 관측소"sv, // ko
        "Stacje pływów"sv, // pl
        "Пости припливів"sv, // uk
        "Gelgit istasyonları"sv, // tr
        "محطات المد والجزر"sv, // ar
        "Σταθμοί παλίρροιας"sv, // el
        "潮汐站"sv, // zh
        "ایستگاه‌های جزر و مد"sv, // fa
        "Станице плиме"sv, // sr
        "Slapové stanice"sv, // cs
        "Stații de maree"sv, // ro
        "Árapályállomások"sv, // hu
    },
    {
        "Tides and currents"sv, // en
        "Mareas y corrientes"sv, // es
        "Marées et courants"sv, // fr
        "Приливы и течения"sv, // ru
        "Gezeiten und Strömungen"sv, // de
        "Marés e correntes"sv, // pt
        "Maree e correnti"sv, // it
        "Getijden en stromingen"sv, // nl
        "Tidevann og strøm"sv, // nb
        "Tidvatten och strömmar"sv, // sv
        "Vuorovedet ja virtaukset"sv, // fi
        "潮汐と潮流"sv, // ja
        "조석과 조류"sv, // ko
        "Pływy i prądy"sv, // pl
        "Припливи й течії"sv, // uk
        "Gelgitler ve akıntılar"sv, // tr
        "المد والجزر والتيارات"sv, // ar
        "Παλίρροιες και ρεύματα"sv, // el
        "潮汐和海流"sv, // zh
        "جزر و مد و جریان‌ها"sv, // fa
        "Плима, осека и струје"sv, // sr
        "Příliv a proudy"sv, // cs
        "Maree și curenți"sv, // ro
        "Árapály és áramlatok"sv, // hu
    },
    {
        "Tilt"sv, // en
        "Inclinación"sv, // es
        "Inclinaison"sv, // fr
        "Наклон"sv, // ru
        "Neigung"sv, // de
        "Inclinação"sv, // pt
        "Inclinazione"sv, // it
        "Helling"sv, // nl
        "Helling"sv, // nb
        "Lutning"sv, // sv
        "Kallistus"sv, // fi
        "傾斜"sv, // ja
        "기울기"sv, // ko
        "Nachylenie"sv, // pl
        "Нахил"sv, // uk
        "Eğim"sv, // tr
        "الميل"sv, // ar
        "Κλίση"sv, // el
        "倾斜"sv, // zh
        "شیب"sv, // fa
        "Нагиб"sv, // sr
        "Sklon"sv, // cs
        "Înclinare"sv, // ro
        "Dőlés"sv, // hu
    },
    {
        "Total"sv, // en
        "Total"sv, // es
        "Total"sv, // fr
        "Всего"sv, // ru
        "Gesamt"sv, // de
        "Total"sv, // pt
        "Totale"sv, // it
        "Totaal"sv, // nl
        "Totalt"sv, // nb
        "Totalt"sv, // sv
        "Yhteensä"sv, // fi
        "合計"sv, // ja
        "합계"sv, // ko
        "Łącznie"sv, // pl
        "Усього"sv, // uk
        "Toplam"sv, // tr
        "الإجمالي"sv, // ar
        "Σύνολο"sv, // el
        "总计"sv, // zh
        "مجموع"sv, // fa
        "Укупно"sv, // sr
        "Celkem"sv, // cs
        "Total"sv, // ro
        "Összesen"sv, // hu
    },
    {
        "Tracking"sv, // en
        "En ruta"sv, // es
        "En route"sv, // fr
        "На курсе"sv, // ru
        "Auf Kurs"sv, // de
        "Em rota"sv, // pt
        "In rotta"sv, // it
        "Op koers"sv, // nl
        "På kurs"sv, // nb
        "På kurs"sv, // sv
        "Reitillä"sv, // fi
        "航行中"sv, // ja
        "항해 중"sv, // ko
        "Na trasie"sv, // pl
        "На курсі"sv, // uk
        "Rotada"sv, // tr
        "على المسار"sv, // ar
        "Σε πορεία"sv, // el
        "跟踪中"sv, // zh
        "در مسیر"sv, // fa
        "На курсу"sv, // sr
        "Na trase"sv, // cs
        "Pe rută"sv, // ro
        "Útvonalon"sv, // hu
    },
    {
        "Turn"sv, // en
        "Giro"sv, // es
        "Virage"sv, // fr
        "Поворот"sv, // ru
        "Kurve"sv, // de
        "Curva"sv, // pt
        "Virata"sv, // it
        "Bocht"sv, // nl
        "Sving"sv, // nb
        "Sväng"sv, // sv
        "Käännös"sv, // fi
        "変針"sv, // ja
        "변침"sv, // ko
        "Zwrot"sv, // pl
        "Поворот"sv, // uk
        "Dönüş"sv, // tr
        "انعطاف"sv, // ar
        "Στροφή"sv, // el
        "转向"sv, // zh
        "گردش"sv, // fa
        "Заокрет"sv, // sr
        "Obrat"sv, // cs
        "Viraj"sv, // ro
        "Forduló"sv, // hu
    },
    {
        "Turn tracking unavailable for a filleted route"sv, // en
        "Sin guiado en curvas redondeadas"sv, // es
        "Guidage indisponible dans les virages arrondis"sv, // fr
        "Ведение по дугам недоступно"sv, // ru
        "Keine Führung auf Kurvenbögen"sv, // de
        "Sem orientação em curvas arredondadas"sv, // pt
        "Guida non disponibile su raccordi curvi"sv, // it
        "Geen begeleiding bij afgeronde bochten"sv, // nl
        "Ingen veiledning i avrundede svinger"sv, // nb
        "Ingen vägledning i rundade girar"sv, // sv
        "Kaarreopastus ei ole käytössä"sv, // fi
        "円弧旋回の案内は利用不可"sv, // ja
        "원호 선회 안내 불가"sv, // ko
        "Brak prowadzenia po łukach"sv, // pl
        "Ведення по дугах недоступне"sv, // uk
        "Yay dönüşlerinde yönlendirme yok"sv, // tr
        "التوجيه على المنعطفات القوسية غير متاح"sv, // ar
        "Χωρίς καθοδήγηση σε καμπύλες στροφές"sv, // el
        "不支持圆弧转向导航"sv, // zh
        "هدایت در پیچ‌های قوسی ممکن نیست"sv, // fa
        "Навођење по луковима није доступно"sv, // sr
        "Navádění v obloucích není dostupné"sv, // cs
        "Ghidarea în viraje rotunjite nu este disponibilă"sv, // ro
        "Íves fordulók követése nem érhető el"sv, // hu
    },
    {
        "Turns"sv, // en
        "Giros"sv, // es
        "Virages"sv, // fr
        "Повороты"sv, // ru
        "Kurswechsel"sv, // de
        "Curvas"sv, // pt
        "Virate"sv, // it
        "Bochten"sv, // nl
        "Svinger"sv, // nb
        "Girningar"sv, // sv
        "Käännökset"sv, // fi
        "変針"sv, // ja
        "변침"sv, // ko
        "Zwroty"sv, // pl
        "Повороти"sv, // uk
        "Dönüşler"sv, // tr
        "انعطافات"sv, // ar
        "Στροφές"sv, // el
        "转向"sv, // zh
        "گردش‌ها"sv, // fa
        "Скретања"sv, // sr
        "Obraty"sv, // cs
        "Viraje"sv, // ro
        "Fordulók"sv, // hu
    },
    {
        "Type"sv, // en
        "Tipo"sv, // es
        "Type"sv, // fr
        "Тип"sv, // ru
        "Typ"sv, // de
        "Tipo"sv, // pt
        "Tipo"sv, // it
        "Type"sv, // nl
        "Type"sv, // nb
        "Typ"sv, // sv
        "Tyyppi"sv, // fi
        "種類"sv, // ja
        "종류"sv, // ko
        "Typ"sv, // pl
        "Тип"sv, // uk
        "Tür"sv, // tr
        "النوع"sv, // ar
        "Τύπος"sv, // el
        "类型"sv, // zh
        "نوع"sv, // fa
        "Тип"sv, // sr
        "Typ"sv, // cs
        "Tip"sv, // ro
        "Típus"sv, // hu
    },
    {
        "UNITS UNKNOWN"sv, // en
        "UNID. DESCON."sv, // es
        "UNITÉ INCONNUE"sv, // fr
        "ЕД. НЕИЗВ."sv, // ru
        "EINHEIT UNKLAR"sv, // de
        "UNID. DESCON."sv, // pt
        "UNITÀ IGNOTE"sv, // it
        "EENH. ONBEKEND"sv, // nl
        "UKJENT ENHET"sv, // nb
        "OKÄND ENHET"sv, // sv
        "YKSIKKÖ AVOIN"sv, // fi
        "単位不明"sv, // ja
        "단위 미상"sv, // ko
        "JEDN. NIEZN."sv, // pl
        "ОД. НЕВІД."sv, // uk
        "BİRİM BELİRSİZ"sv, // tr
        "وحدة مجهولة"sv, // ar
        "ΑΓΝΩΣΤΗ ΜΟΝ."sv, // el
        "单位未知"sv, // zh
        "واحد نامشخص"sv, // fa
        "НЕПОЗН. ЈЕД."sv, // sr
        "NEZNÁMÉ JEDN."sv, // cs
        "UNITĂȚI NECUN."sv, // ro
        "ISMERETLEN"sv, // hu
    },
    {
        "US inland (USACE)"sv, // en
        "Interior EE. UU. (USACE)"sv, // es
        "Fluvial USA (USACE)"sv, // fr
        "Реки США (USACE)"sv, // ru
        "USA Binnen (USACE)"sv, // de
        "Interior EUA (USACE)"sv, // pt
        "Acque interne USA (USACE)"sv, // it
        "Binnenwater VS (USACE)"sv, // nl
        "USA innland (USACE)"sv, // nb
        "USA inland (USACE)"sv, // sv
        "USA sisävedet (USACE)"sv, // fi
        "米国内水面 (USACE)"sv, // ja
        "미국 내륙 (USACE)"sv, // ko
        "Śródlądowe USA (USACE)"sv, // pl
        "Річки США (USACE)"sv, // uk
        "ABD iç suları (USACE)"sv, // tr
        "مياه أمريكا الداخلية (USACE)"sv, // ar
        "Ποτάμια ΗΠΑ (USACE)"sv, // el
        "美国内河 (USACE)"sv, // zh
        "آب‌های داخلی آمریکا (USACE)"sv, // fa
        "Реке САД (USACE)"sv, // sr
        "Řeky USA (USACE)"sv, // cs
        "Ape interne SUA (USACE)"sv, // ro
        "USA belvizei (USACE)"sv, // hu
    },
    {
        "Unavailable"sv, // en
        "No disponible"sv, // es
        "Indisponible"sv, // fr
        "Недоступно"sv, // ru
        "Nicht verfügbar"sv, // de
        "Indisponível"sv, // pt
        "Non disponibile"sv, // it
        "Niet beschikbaar"sv, // nl
        "Utilgjengelig"sv, // nb
        "Ej tillgänglig"sv, // sv
        "Ei saatavilla"sv, // fi
        "利用不可"sv, // ja
        "사용 불가"sv, // ko
        "Niedostępna"sv, // pl
        "Недоступно"sv, // uk
        "Kullanılamıyor"sv, // tr
        "غير متاح"sv, // ar
        "Μη διαθέσιμο"sv, // el
        "不可用"sv, // zh
        "در دسترس نیست"sv, // fa
        "Недоступно"sv, // sr
        "Nedostupné"sv, // cs
        "Indisponibil"sv, // ro
        "Nem elérhető"sv, // hu
    },
    {
        "Under-keel clearance"sv, // en
        "Margen bajo la quilla"sv, // es
        "Marge sous la quille"sv, // fr
        "Запас под килем"sv, // ru
        "Abstand unter Kiel"sv, // de
        "Folga sob a quilha"sv, // pt
        "Margine sotto chiglia"sv, // it
        "Ruimte onder de kiel"sv, // nl
        "Klaring under kjølen"sv, // nb
        "Marginal under köl"sv, // sv
        "Kölivara"sv, // fi
        "船底余裕"sv, // ja
        "선저 여유"sv, // ko
        "Zapas pod kilem"sv, // pl
        "Запас під кілем"sv, // uk
        "Omurga altı payı"sv, // tr
        "خلوص أسفل العارضة"sv, // ar
        "Περιθώριο καρίνας"sv, // el
        "富余水深"sv, // zh
        "فاصله زیر کیل"sv, // fa
        "Размак испод кобилице"sv, // sr
        "Rezerva pod kýlem"sv, // cs
        "Marjă sub chilă"sv, // ro
        "Tőkesúly alatti tér"sv, // hu
    },
    {
        "Undo"sv, // en
        "Deshacer"sv, // es
        "Annuler"sv, // fr
        "Отменить"sv, // ru
        "Rückgängig"sv, // de
        "Desfazer"sv, // pt
        "Annulla"sv, // it
        "Ongedaan"sv, // nl
        "Angre"sv, // nb
        "Ångra"sv, // sv
        "Kumoa"sv, // fi
        "元に戻す"sv, // ja
        "실행 취소"sv, // ko
        "Cofnij"sv, // pl
        "Скасувати"sv, // uk
        "Geri al"sv, // tr
        "تراجع"sv, // ar
        "Αναίρεση"sv, // el
        "撤销"sv, // zh
        "واگرد"sv, // fa
        "Опозови"sv, // sr
        "Zpět"sv, // cs
        "Anulează"sv, // ro
        "Visszavonás"sv, // hu
    },
    {
        "Units"sv, // en
        "Unidades"sv, // es
        "Unités"sv, // fr
        "Единицы"sv, // ru
        "Einheiten"sv, // de
        "Unidades"sv, // pt
        "Unità"sv, // it
        "Eenheden"sv, // nl
        "Enheter"sv, // nb
        "Enheter"sv, // sv
        "Yksiköt"sv, // fi
        "単位"sv, // ja
        "단위"sv, // ko
        "Jednostki"sv, // pl
        "Одиниці"sv, // uk
        "Birimler"sv, // tr
        "الوحدات"sv, // ar
        "Μονάδες"sv, // el
        "单位"sv, // zh
        "واحدها"sv, // fa
        "Јединице"sv, // sr
        "Jednotky"sv, // cs
        "Unități"sv, // ro
        "Egységek"sv, // hu
    },
    {
        "Unknown elevation"sv, // en
        "Elevación desconocida"sv, // es
        "Hauteur inconnue"sv, // fr
        "Высота неизвестна"sv, // ru
        "Höhe unbekannt"sv, // de
        "Altura desconhecida"sv, // pt
        "Altezza sconosciuta"sv, // it
        "Hoogte onbekend"sv, // nl
        "Ukjent høyde"sv, // nb
        "Okänd höjd"sv, // sv
        "Korkeus tuntematon"sv, // fi
        "高さ不明"sv, // ja
        "높이 알 수 없음"sv, // ko
        "Nieznana wysokość"sv, // pl
        "Висота невідома"sv, // uk
        "Yükseklik bilinmiyor"sv, // tr
        "ارتفاع غير معروف"sv, // ar
        "Άγνωστο ύψος"sv, // el
        "高度未知"sv, // zh
        "ارتفاع نامشخص"sv, // fa
        "Непозната висина"sv, // sr
        "Neznámá výška"sv, // cs
        "Înălțime necunoscută"sv, // ro
        "Ismeretlen magasság"sv, // hu
    },
    {
        "Unpacking"sv, // en
        "Descomprimiendo"sv, // es
        "Décompression"sv, // fr
        "Распаковка"sv, // ru
        "Entpacken"sv, // de
        "A descomprimir"sv, // pt
        "Decompressione"sv, // it
        "Uitpakken"sv, // nl
        "Pakker ut"sv, // nb
        "Packar upp"sv, // sv
        "Puretaan"sv, // fi
        "展開中"sv, // ja
        "압축 해제 중"sv, // ko
        "Rozpakowywanie"sv, // pl
        "Розпакування"sv, // uk
        "Arşiv açılıyor"sv, // tr
        "فك الضغط"sv, // ar
        "Αποσυμπίεση"sv, // el
        "正在解压"sv, // zh
        "باز کردن بسته"sv, // fa
        "Распакивање"sv, // sr
        "Rozbalování"sv, // cs
        "Dezarhivare"sv, // ro
        "Kicsomagolás"sv, // hu
    },
    {
        "Unpin"sv, // en
        "Soltar"sv, // es
        "Libérer"sv, // fr
        "Открепить"sv, // ru
        "Lösen"sv, // de
        "Soltar"sv, // pt
        "Sblocca"sv, // it
        "Losmaken"sv, // nl
        "Løsne"sv, // nb
        "Lossa"sv, // sv
        "Irrota"sv, // fi
        "固定解除"sv, // ja
        "고정 해제"sv, // ko
        "Odepnij"sv, // pl
        "Відкріпити"sv, // uk
        "Çöz"sv, // tr
        "إلغاء التثبيت"sv, // ar
        "Αποδέσμευση"sv, // el
        "取消固定"sv, // zh
        "آزاد"sv, // fa
        "Откачи"sv, // sr
        "Odepnout"sv, // cs
        "Desprinde"sv, // ro
        "Feloldás"sv, // hu
    },
    {
        "Up one folder"sv, // en
        "Subir una carpeta"sv, // es
        "Dossier parent"sv, // fr
        "На уровень выше"sv, // ru
        "Eine Ebene höher"sv, // de
        "Pasta superior"sv, // pt
        "Cartella superiore"sv, // it
        "Map omhoog"sv, // nl
        "Ett nivå opp"sv, // nb
        "En nivå upp"sv, // sv
        "Taso ylöspäin"sv, // fi
        "一つ上へ"sv, // ja
        "상위 폴더"sv, // ko
        "Poziom wyżej"sv, // pl
        "На рівень вище"sv, // uk
        "Üst klasör"sv, // tr
        "مجلد أعلى"sv, // ar
        "Ένα επίπεδο πάνω"sv, // el
        "上一级"sv, // zh
        "یک سطح بالاتر"sv, // fa
        "Ниво изнад"sv, // sr
        "O úroveň výš"sv, // cs
        "Un nivel mai sus"sv, // ro
        "Egy szinttel feljebb"sv, // hu
    },
    {
        "Update"sv, // en
        "Actualizar"sv, // es
        "Mise à jour"sv, // fr
        "Обновить"sv, // ru
        "Aktualisieren"sv, // de
        "Atualizar"sv, // pt
        "Aggiorna"sv, // it
        "Bijwerken"sv, // nl
        "Oppdater"sv, // nb
        "Uppdatera"sv, // sv
        "Päivitä"sv, // fi
        "更新"sv, // ja
        "업데이트"sv, // ko
        "Aktualizuj"sv, // pl
        "Оновити"sv, // uk
        "Güncelle"sv, // tr
        "تحديث"sv, // ar
        "Ενημέρωση"sv, // el
        "更新"sv, // zh
        "به‌روزرسانی"sv, // fa
        "Ажурирај"sv, // sr
        "Aktualizovat"sv, // cs
        "Actualizează"sv, // ro
        "Frissítés"sv, // hu
    },
    {
        "Updating view coverage"sv, // en
        "Actualizando cobertura"sv, // es
        "Mise à jour de la couverture"sv, // fr
        "Обновление покрытия"sv, // ru
        "Abdeckung aktualisieren"sv, // de
        "Atualizando cobertura"sv, // pt
        "Aggiornamento copertura"sv, // it
        "Dekking bijwerken"sv, // nl
        "Oppdaterer dekning"sv, // nb
        "Uppdaterar täckning"sv, // sv
        "Päivitetään kattavuutta"sv, // fi
        "表示範囲更新中"sv, // ja
        "범위 갱신 중"sv, // ko
        "Aktualizacja pokrycia"sv, // pl
        "Оновлення покриття"sv, // uk
        "Kapsam güncelleniyor"sv, // tr
        "تحديث التغطية"sv, // ar
        "Ενημέρωση κάλυψης"sv, // el
        "正在更新覆盖范围"sv, // zh
        "به‌روزرسانی پوشش"sv, // fa
        "Ажурирање покривености"sv, // sr
        "Aktualizace pokrytí"sv, // cs
        "Actualizare acoperire"sv, // ro
        "Lefedettség frissítése"sv, // hu
    },
    {
        "Use installed charts only"sv, // en
        "Usar solo cartas instaladas"sv, // es
        "Utiliser les cartes installées"sv, // fr
        "Только установленные карты"sv, // ru
        "Nur installierte Karten verwenden"sv, // de
        "Usar apenas cartas instaladas"sv, // pt
        "Usa solo le carte installate"sv, // it
        "Alleen geïnstalleerde kaarten"sv, // nl
        "Bruk bare installerte kart"sv, // nb
        "Använd bara installerade kartor"sv, // sv
        "Käytä vain asennettuja karttoja"sv, // fi
        "インストール済みの海図のみ"sv, // ja
        "설치된 해도만 사용"sv, // ko
        "Tylko zainstalowane mapy"sv, // pl
        "Лише встановлені карти"sv, // uk
        "Yalnızca kurulu haritaları kullan"sv, // tr
        "استخدم الخرائط المثبتة فقط"sv, // ar
        "Μόνο εγκατεστημένοι χάρτες"sv, // el
        "仅使用已安装的海图"sv, // zh
        "فقط نقشه‌های نصب‌شده"sv, // fa
        "Само инсталиране карте"sv, // sr
        "Jen nainstalované mapy"sv, // cs
        "Doar hărțile instalate"sv, // ro
        "Csak telepített térképek"sv, // hu
    },
    {
        "Use route"sv, // en
        "Usar ruta"sv, // es
        "Utiliser"sv, // fr
        "Принять"sv, // ru
        "Übernehmen"sv, // de
        "Usar rota"sv, // pt
        "Usa rotta"sv, // it
        "Gebruik"sv, // nl
        "Bruk rute"sv, // nb
        "Använd"sv, // sv
        "Käytä"sv, // fi
        "航路を採用"sv, // ja
        "항로 사용"sv, // ko
        "Użyj trasy"sv, // pl
        "Прийняти"sv, // uk
        "Rotayı kullan"sv, // tr
        "استخدم المسار"sv, // ar
        "Επιλογή"sv, // el
        "采用航线"sv, // zh
        "استفاده"sv, // fa
        "Користи"sv, // sr
        "Použít"sv, // cs
        "Folosește"sv, // ro
        "Elfogadás"sv, // hu
    },
    {
        "Use this folder"sv, // en
        "Usar esta carpeta"sv, // es
        "Utiliser ce dossier"sv, // fr
        "Выбрать эту папку"sv, // ru
        "Diesen Ordner verwenden"sv, // de
        "Usar esta pasta"sv, // pt
        "Usa questa cartella"sv, // it
        "Deze map gebruiken"sv, // nl
        "Bruk denne mappen"sv, // nb
        "Använd mappen"sv, // sv
        "Käytä tätä kansiota"sv, // fi
        "このフォルダーを使用"sv, // ja
        "이 폴더 사용"sv, // ko
        "Użyj tego folderu"sv, // pl
        "Вибрати цю теку"sv, // uk
        "Bu klasörü kullan"sv, // tr
        "استخدم هذا المجلد"sv, // ar
        "Χρήση φακέλου"sv, // el
        "使用此文件夹"sv, // zh
        "استفاده از این پوشه"sv, // fa
        "Користи ову фасциклу"sv, // sr
        "Použít tuto složku"sv, // cs
        "Folosește acest dosar"sv, // ro
        "Mappa használata"sv, // hu
    },
    {
        "VMG + plan"sv, // en
        "VMG + plan"sv, // es
        "VMG + plan"sv, // fr
        "VMG + план"sv, // ru
        "VMG + Plan"sv, // de
        "VMG + plano"sv, // pt
        "VMG + piano"sv, // it
        "VMG + plan"sv, // nl
        "VMG + plan"sv, // nb
        "VMG + plan"sv, // sv
        "VMG + suunnitelma"sv, // fi
        "VMG + 計画"sv, // ja
        "VMG + 계획"sv, // ko
        "VMG + plan"sv, // pl
        "VMG + план"sv, // uk
        "VMG + plan"sv, // tr
        "VMG + الخطة"sv, // ar
        "VMG + σχέδιο"sv, // el
        "VMG + 计划"sv, // zh
        "VMG + برنامه"sv, // fa
        "VMG + план"sv, // sr
        "VMG + plán"sv, // cs
        "VMG + plan"sv, // ro
        "VMG + terv"sv, // hu
    },
    {
        "Validating"sv, // en
        "Validando"sv, // es
        "Validation"sv, // fr
        "Проверка данных"sv, // ru
        "Daten prüfen"sv, // de
        "A validar"sv, // pt
        "Convalida"sv, // it
        "Gegevens controleren"sv, // nl
        "Validerer"sv, // nb
        "Validerar"sv, // sv
        "Vahvistetaan"sv, // fi
        "データ検証中"sv, // ja
        "검증 중"sv, // ko
        "Sprawdzanie danych"sv, // pl
        "Перевірка даних"sv, // uk
        "Doğrulanıyor"sv, // tr
        "فحص البيانات"sv, // ar
        "Έλεγχος δεδομένων"sv, // el
        "正在验证数据"sv, // zh
        "اعتبارسنجی"sv, // fa
        "Потврда података"sv, // sr
        "Kontrola dat"sv, // cs
        "Validare"sv, // ro
        "Adatok ellenőrzése"sv, // hu
    },
    {
        "Vector"sv, // en
        "Vector"sv, // es
        "Vecteur"sv, // fr
        "Вектор"sv, // ru
        "Vektor"sv, // de
        "Vetor"sv, // pt
        "Vettore"sv, // it
        "Vector"sv, // nl
        "Vektor"sv, // nb
        "Vektor"sv, // sv
        "Vektori"sv, // fi
        "ベクトル"sv, // ja
        "벡터"sv, // ko
        "Wektor"sv, // pl
        "Вектор"sv, // uk
        "Vektör"sv, // tr
        "متجهي"sv, // ar
        "Διάνυσμα"sv, // el
        "矢量"sv, // zh
        "برداری"sv, // fa
        "Вектор"sv, // sr
        "Vektor"sv, // cs
        "Vector"sv, // ro
        "Vektor"sv, // hu
    },
    {
        "Vector charts"sv, // en
        "Cartas vectoriales"sv, // es
        "Cartes vectorielles"sv, // fr
        "Векторные карты"sv, // ru
        "Vektorkarten"sv, // de
        "Cartas vetoriais"sv, // pt
        "Carte vettoriali"sv, // it
        "Vectorkaarten"sv, // nl
        "Vektorkart"sv, // nb
        "Vektorsjökort"sv, // sv
        "Vektorikartat"sv, // fi
        "ベクター海図"sv, // ja
        "벡터 해도"sv, // ko
        "Mapy wektorowe"sv, // pl
        "Векторні карти"sv, // uk
        "Vektör haritalar"sv, // tr
        "خرائط متجهة"sv, // ar
        "Διανυσματικοί χάρτες"sv, // el
        "矢量海图"sv, // zh
        "نقشه‌های برداری"sv, // fa
        "Векторске карте"sv, // sr
        "Vektorové mapy"sv, // cs
        "Hărți vectoriale"sv, // ro
        "Vektoros térképek"sv, // hu
    },
    {
        "Velocity unavailable"sv, // en
        "Sin velocidad"sv, // es
        "Vitesse inconnue"sv, // fr
        "Нет скорости"sv, // ru
        "Tempo fehlt"sv, // de
        "Sem velocidade"sv, // pt
        "Velocità assente"sv, // it
        "Geen snelheid"sv, // nl
        "Mangler fart"sv, // nb
        "Fart saknas"sv, // sv
        "Ei nopeutta"sv, // fi
        "船速不明"sv, // ja
        "속도 없음"sv, // ko
        "Brak prędkości"sv, // pl
        "Немає швидкості"sv, // uk
        "Hız yok"sv, // tr
        "السرعة مجهولة"sv, // ar
        "Άγνωστη ταχύτητα"sv, // el
        "航速未知"sv, // zh
        "سرعت نامشخص"sv, // fa
        "Брзина непозната"sv, // sr
        "Chybí rychlost"sv, // cs
        "Viteză lipsă"sv, // ro
        "Nincs sebesség"sv, // hu
    },
    {
        "Verified"sv, // en
        "Verificado"sv, // es
        "Vérifié"sv, // fr
        "Проверено"sv, // ru
        "Geprüft"sv, // de
        "Verificado"sv, // pt
        "Verificato"sv, // it
        "Gecontroleerd"sv, // nl
        "Kontrollert"sv, // nb
        "Kontrollerad"sv, // sv
        "Tarkistettu"sv, // fi
        "確認済み"sv, // ja
        "확인 완료"sv, // ko
        "Sprawdzono"sv, // pl
        "Перевірено"sv, // uk
        "Doğrulandı"sv, // tr
        "تم التحقق"sv, // ar
        "Επαληθεύτηκε"sv, // el
        "已验证"sv, // zh
        "بررسی شد"sv, // fa
        "Проверено"sv, // sr
        "Ověřeno"sv, // cs
        "Verificat"sv, // ro
        "Ellenőrizve"sv, // hu
    },
    {
        "Verify basemap and continue"sv, // en
        "Verificar mapa y seguir"sv, // es
        "Vérifier le fond et continuer"sv, // fr
        "Проверить карту мира и продолжить"sv, // ru
        "Karte prüfen und weiter"sv, // de
        "Verificar mapa e continuar"sv, // pt
        "Verifica carta base e continua"sv, // it
        "Wereldkaart controleren en doorgaan"sv, // nl
        "Sjekk verdenskartet og fortsett"sv, // nb
        "Kontrollera världskartan och fortsätt"sv, // sv
        "Tarkista maailmankartta ja jatka"sv, // fi
        "基本図を確認して続行"sv, // ja
        "기본 지도 확인 후 계속"sv, // ko
        "Sprawdź mapę świata i kontynuuj"sv, // pl
        "Перевірити карту світу й далі"sv, // uk
        "Haritayı doğrula ve devam et"sv, // tr
        "تحقق من الخريطة وتابع"sv, // ar
        "Έλεγχος χάρτη και συνέχεια"sv, // el
        "验证底图并继续"sv, // zh
        "بررسی نقشه و ادامه"sv, // fa
        "Провери карту света и настави"sv, // sr
        "Ověřit mapu světa a pokračovat"sv, // cs
        "Verifică harta și continuă"sv, // ro
        "Világtérkép ellenőrzése és tovább"sv, // hu
    },
    {
        "Verify installation"sv, // en
        "Verificar instalación"sv, // es
        "Vérifier l’installation"sv, // fr
        "Проверить установку"sv, // ru
        "Installation prüfen"sv, // de
        "Verificar instalação"sv, // pt
        "Verifica installazione"sv, // it
        "Installatie controleren"sv, // nl
        "Sjekk installasjonen"sv, // nb
        "Kontrollera installationen"sv, // sv
        "Tarkista asennus"sv, // fi
        "インストールを確認"sv, // ja
        "설치 확인"sv, // ko
        "Sprawdź instalację"sv, // pl
        "Перевірити встановлення"sv, // uk
        "Kurulumu doğrula"sv, // tr
        "تحقق من التثبيت"sv, // ar
        "Έλεγχος εγκατάστασης"sv, // el
        "验证安装"sv, // zh
        "بررسی نصب"sv, // fa
        "Провери инсталацију"sv, // sr
        "Ověřit instalaci"sv, // cs
        "Verifică instalarea"sv, // ro
        "Telepítés ellenőrzése"sv, // hu
    },
    {
        "Verifying"sv, // en
        "Verificando"sv, // es
        "Vérification"sv, // fr
        "Проверка"sv, // ru
        "Überprüfung"sv, // de
        "A verificar"sv, // pt
        "Verifica"sv, // it
        "Controleren"sv, // nl
        "Kontrollerer"sv, // nb
        "Verifierar"sv, // sv
        "Tarkistetaan"sv, // fi
        "確認中"sv, // ja
        "확인 중"sv, // ko
        "Weryfikacja"sv, // pl
        "Перевірка"sv, // uk
        "Kontrol ediliyor"sv, // tr
        "جارٍ التحقق"sv, // ar
        "Επαλήθευση"sv, // el
        "正在校验"sv, // zh
        "در حال بررسی"sv, // fa
        "Провера"sv, // sr
        "Ověřování"sv, // cs
        "Verificare"sv, // ro
        "Ellenőrzés"sv, // hu
    },
    {
        "Vessel"sv, // en
        "Barco"sv, // es
        "Navire"sv, // fr
        "Судно"sv, // ru
        "Schiff"sv, // de
        "Barco"sv, // pt
        "Barca"sv, // it
        "Schip"sv, // nl
        "Fartøy"sv, // nb
        "Fartyg"sv, // sv
        "Alus"sv, // fi
        "船舶"sv, // ja
        "선박"sv, // ko
        "Statek"sv, // pl
        "Судно"sv, // uk
        "Tekne"sv, // tr
        "السفينة"sv, // ar
        "Σκάφος"sv, // el
        "船舶"sv, // zh
        "شناور"sv, // fa
        "Пловило"sv, // sr
        "Plavidlo"sv, // cs
        "Navă"sv, // ro
        "Hajó"sv, // hu
    },
    {
        "Vessel outline"sv, // en
        "Contorno del barco"sv, // es
        "Contour du bateau"sv, // fr
        "Контур судна"sv, // ru
        "Schiffsumriss"sv, // de
        "Contorno do barco"sv, // pt
        "Sagoma imbarcazione"sv, // it
        "Scheepsomtrek"sv, // nl
        "Fartøyomriss"sv, // nb
        "Fartygskontur"sv, // sv
        "Aluksen ääriviiva"sv, // fi
        "船体輪郭"sv, // ja
        "선박 윤곽"sv, // ko
        "Obrys statku"sv, // pl
        "Контур судна"sv, // uk
        "Gemi dış hattı"sv, // tr
        "محيط السفينة"sv, // ar
        "Περίγραμμα σκάφους"sv, // el
        "船体轮廓"sv, // zh
        "طرح شناور"sv, // fa
        "Обрис пловила"sv, // sr
        "Obrys plavidla"sv, // cs
        "Contur navă"sv, // ro
        "Hajó körvonala"sv, // hu
    },
    {
        "Viewer"sv, // en
        "Visor"sv, // es
        "Visionneuse"sv, // fr
        "Просмотр"sv, // ru
        "Anzeige"sv, // de
        "Visualizador"sv, // pt
        "Visualizzatore"sv, // it
        "Weergave"sv, // nl
        "Visning"sv, // nb
        "Visare"sv, // sv
        "Katselin"sv, // fi
        "ビューア"sv, // ja
        "뷰어"sv, // ko
        "Podgląd"sv, // pl
        "Перегляд"sv, // uk
        "Görüntüleyici"sv, // tr
        "العارض"sv, // ar
        "Προβολή"sv, // el
        "查看器"sv, // zh
        "نمایشگر"sv, // fa
        "Приказ"sv, // sr
        "Prohlížeč"sv, // cs
        "Vizualizator"sv, // ro
        "Megjelenítő"sv, // hu
    },
    {
        "Waiting for basemap"sv, // en
        "Esperando mapa mundial"sv, // es
        "Attente du fond de carte"sv, // fr
        "Ждём карту мира"sv, // ru
        "Wartet auf Weltkarte"sv, // de
        "A aguardar o mapa mundial"sv, // pt
        "Attesa della carta mondiale"sv, // it
        "Wacht op wereldkaart"sv, // nl
        "Venter på verdenskart"sv, // nb
        "Väntar på världskartan"sv, // sv
        "Odottaa maailmankarttaa"sv, // fi
        "世界地図を待機中"sv, // ja
        "세계 지도 대기 중"sv, // ko
        "Czeka na mapę świata"sv, // pl
        "Очікування карти світу"sv, // uk
        "Dünya haritası bekleniyor"sv, // tr
        "بانتظار خريطة العالم"sv, // ar
        "Αναμονή παγκόσμιου χάρτη"sv, // el
        "等待世界底图"sv, // zh
        "منتظر نقشه جهان"sv, // fa
        "Чека карту света"sv, // sr
        "Čeká na mapu světa"sv, // cs
        "Așteaptă harta lumii"sv, // ro
        "A világtérképre vár"sv, // hu
    },
    {
        "Waiting for data"sv, // en
        "Esperando datos"sv, // es
        "Attente des données"sv, // fr
        "Ожидание данных"sv, // ru
        "Wartet auf Daten"sv, // de
        "A aguardar dados"sv, // pt
        "In attesa di dati"sv, // it
        "Wacht op gegevens"sv, // nl
        "Venter på data"sv, // nb
        "Väntar på data"sv, // sv
        "Odotetaan tietoja"sv, // fi
        "データ受信待ち"sv, // ja
        "데이터 대기 중"sv, // ko
        "Czeka na dane"sv, // pl
        "Очікування даних"sv, // uk
        "Veri bekleniyor"sv, // tr
        "بانتظار البيانات"sv, // ar
        "Αναμονή δεδομένων"sv, // el
        "等待数据"sv, // zh
        "منتظر داده‌ها"sv, // fa
        "Чека податке"sv, // sr
        "Čeká na data"sv, // cs
        "Așteaptă date"sv, // ro
        "Adatokra vár"sv, // hu
    },
    {
        "Waiting for installer"sv, // en
        "Espera de instalación"sv, // es
        "Installation en cours"sv, // fr
        "Ждём установки"sv, // ru
        "Wartet auf Installation"sv, // de
        "A aguardar instalação"sv, // pt
        "Attesa installazione"sv, // it
        "Wacht op installatie"sv, // nl
        "Venter på installasjon"sv, // nb
        "Väntar på installation"sv, // sv
        "Odottaa asennusta"sv, // fi
        "他のインストールを待機中"sv, // ja
        "설치 대기 중"sv, // ko
        "Czeka na instalację"sv, // pl
        "Очікування встановлення"sv, // uk
        "Kurulum bekleniyor"sv, // tr
        "بانتظار التثبيت"sv, // ar
        "Αναμονή εγκατάστασης"sv, // el
        "等待安装"sv, // zh
        "منتظر نصب"sv, // fa
        "Чека инсталацију"sv, // sr
        "Čeká na instalaci"sv, // cs
        "Așteaptă instalarea"sv, // ro
        "Telepítésre vár"sv, // hu
    },
    {
        "Waiting for world 3D"sv, // en
        "Esperando relieve 3D"sv, // es
        "Attente du relief mondial"sv, // fr
        "Ждём рельеф мира"sv, // ru
        "Wartet auf Weltrelief"sv, // de
        "A aguardar o relevo mundial"sv, // pt
        "Attesa del rilievo mondiale"sv, // it
        "Wacht op wereldreliëf"sv, // nl
        "Venter på globalt relieff"sv, // nb
        "Väntar på global relief"sv, // sv
        "Odottaa maailman 3D-karttaa"sv, // fi
        "世界の3D地形を待機中"sv, // ja
        "세계 3D 지형 대기 중"sv, // ko
        "Czeka na relief świata"sv, // pl
        "Очікування рельєфу світу"sv, // uk
        "Dünya rölyefi bekleniyor"sv, // tr
        "بانتظار التضاريس العالمية"sv, // ar
        "Αναμονή παγκόσμιου αναγλύφου"sv, // el
        "等待全球三维地形"sv, // zh
        "منتظر پستی و بلندی جهان"sv, // fa
        "Чека рељеф света"sv, // sr
        "Čeká na světový reliéf"sv, // cs
        "Așteaptă relieful global"sv, // ro
        "A világ domborzatára vár"sv, // hu
    },
    {
        "Welcome"sv, // en
        "Inicio"sv, // es
        "Accueil"sv, // fr
        "Начало"sv, // ru
        "Start"sv, // de
        "Início"sv, // pt
        "Inizio"sv, // it
        "Welkom"sv, // nl
        "Velkommen"sv, // nb
        "Välkommen"sv, // sv
        "Alku"sv, // fi
        "開始"sv, // ja
        "시작"sv, // ko
        "Początek"sv, // pl
        "Початок"sv, // uk
        "Başlangıç"sv, // tr
        "البداية"sv, // ar
        "Αρχή"sv, // el
        "欢迎"sv, // zh
        "آغاز"sv, // fa
        "Почетак"sv, // sr
        "Začátek"sv, // cs
        "Început"sv, // ro
        "Kezdés"sv, // hu
    },
    {
        "Welcome aboard"sv, // en
        "Bienvenido a bordo"sv, // es
        "Bienvenue à bord"sv, // fr
        "Добро пожаловать!"sv, // ru
        "Willkommen an Bord"sv, // de
        "Bem-vindo a bordo"sv, // pt
        "Benvenuto a bordo"sv, // it
        "Welkom aan boord"sv, // nl
        "Velkommen om bord"sv, // nb
        "Välkommen ombord"sv, // sv
        "Tervetuloa alukselle"sv, // fi
        "ようこそ"sv, // ja
        "승선을 환영합니다"sv, // ko
        "Witamy na pokładzie"sv, // pl
        "Вітаємо на борту"sv, // uk
        "Hoş geldiniz"sv, // tr
        "أهلًا بك على متن القارب"sv, // ar
        "Καλώς ορίσατε"sv, // el
        "欢迎登船"sv, // zh
        "خوش آمدید"sv, // fa
        "Добро дошли на брод"sv, // sr
        "Vítejte na palubě"sv, // cs
        "Bun venit la bord"sv, // ro
        "Üdv a fedélzeten"sv, // hu
    },
    {
        "Welcome to BBN Chartplotter"sv, // en
        "Bienvenido a BBN Chartplotter"sv, // es
        "Bienvenue dans BBN Chartplotter"sv, // fr
        "Добро пожаловать в BBN Chartplotter"sv, // ru
        "Willkommen bei BBN Chartplotter"sv, // de
        "Bem-vindo ao BBN Chartplotter"sv, // pt
        "Benvenuto in BBN Chartplotter"sv, // it
        "Welkom bij BBN Chartplotter"sv, // nl
        "Velkommen til BBN Chartplotter"sv, // nb
        "Välkommen till BBN Chartplotter"sv, // sv
        "Tervetuloa BBN Chartplotteriin"sv, // fi
        "BBN Chartplotter へようこそ"sv, // ja
        "BBN Chartplotter에 오신 것을 환영합니다"sv, // ko
        "Witamy w BBN Chartplotter"sv, // pl
        "Вітаємо в BBN Chartplotter"sv, // uk
        "BBN Chartplotter’a hoş geldiniz"sv, // tr
        "مرحبًا بك في BBN Chartplotter"sv, // ar
        "Καλώς ήρθατε στο BBN Chartplotter"sv, // el
        "欢迎使用 BBN Chartplotter"sv, // zh
        "به BBN Chartplotter خوش آمدید"sv, // fa
        "Добро дошли у BBN Chartplotter"sv, // sr
        "Vítejte v BBN Chartplotter"sv, // cs
        "Bun venit în BBN Chartplotter"sv, // ro
        "Üdvözli a BBN Chartplotter"sv, // hu
    },
    {
        "Working…"sv, // en
        "En curso…"sv, // es
        "En cours…"sv, // fr
        "Обработка…"sv, // ru
        "In Arbeit…"sv, // de
        "A processar…"sv, // pt
        "In corso…"sv, // it
        "Bezig…"sv, // nl
        "Jobber…"sv, // nb
        "Arbetar…"sv, // sv
        "Käsitellään…"sv, // fi
        "処理中…"sv, // ja
        "작업 중…"sv, // ko
        "Przetwarzanie…"sv, // pl
        "Обробка…"sv, // uk
        "İşleniyor…"sv, // tr
        "جارٍ العمل…"sv, // ar
        "Επεξεργασία…"sv, // el
        "处理中…"sv, // zh
        "در حال انجام…"sv, // fa
        "Обрада…"sv, // sr
        "Pracuji…"sv, // cs
        "Se lucrează…"sv, // ro
        "Folyamatban…"sv, // hu
    },
    {
        "World"sv, // en
        "Mundo"sv, // es
        "Monde"sv, // fr
        "Мир"sv, // ru
        "Welt"sv, // de
        "Mundo"sv, // pt
        "Mondo"sv, // it
        "Wereld"sv, // nl
        "Verden"sv, // nb
        "Värld"sv, // sv
        "Maailma"sv, // fi
        "世界"sv, // ja
        "세계"sv, // ko
        "Świat"sv, // pl
        "Світ"sv, // uk
        "Dünya"sv, // tr
        "العالم"sv, // ar
        "Κόσμος"sv, // el
        "世界"sv, // zh
        "جهان"sv, // fa
        "Свет"sv, // sr
        "Svět"sv, // cs
        "Lume"sv, // ro
        "Világ"sv, // hu
    },
    {
        "World 3D relief"sv, // en
        "Relieve 3D mundial"sv, // es
        "Relief mondial 3D"sv, // fr
        "Рельеф мира в 3D"sv, // ru
        "Weltweites 3D-Relief"sv, // de
        "Relevo mundial 3D"sv, // pt
        "Rilievo mondiale 3D"sv, // it
        "Wereldreliëf in 3D"sv, // nl
        "Verdensrelieff i 3D"sv, // nb
        "Världsrelief i 3D"sv, // sv
        "Maailman 3D-maasto"sv, // fi
        "世界の3D地形"sv, // ja
        "세계 3D 지형"sv, // ko
        "Rzeźba świata 3D"sv, // pl
        "Рельєф світу в 3D"sv, // uk
        "Dünya 3B yer şekilleri"sv, // tr
        "تضاريس العالم ثلاثية الأبعاد"sv, // ar
        "Παγκόσμιο ανάγλυφο 3D"sv, // el
        "全球三维地形"sv, // zh
        "ناهمواری‌های سه‌بعدی جهان"sv, // fa
        "Рељеф света у 3Д"sv, // sr
        "3D reliéf světa"sv, // cs
        "Relief mondial 3D"sv, // ro
        "A világ 3D-s domborzata"sv, // hu
    },
    {
        "World basemap"sv, // en
        "Mapa mundial"sv, // es
        "Fond de carte mondial"sv, // fr
        "Карта мира"sv, // ru
        "Weltkarte"sv, // de
        "Mapa mundial"sv, // pt
        "Carta mondiale"sv, // it
        "Wereldkaart"sv, // nl
        "Verdenskart"sv, // nb
        "Världskarta"sv, // sv
        "Maailmankartta"sv, // fi
        "世界地図"sv, // ja
        "세계 지도"sv, // ko
        "Mapa świata"sv, // pl
        "Карта світу"sv, // uk
        "Dünya haritası"sv, // tr
        "خريطة العالم"sv, // ar
        "Παγκόσμιος χάρτης"sv, // el
        "世界底图"sv, // zh
        "نقشه جهان"sv, // fa
        "Карта света"sv, // sr
        "Mapa světa"sv, // cs
        "Harta lumii"sv, // ro
        "Világtérkép"sv, // hu
    },
    {
        "World basemap required"sv, // en
        "Se necesita el mapa mundial"sv, // es
        "Fond de carte mondial requis"sv, // fr
        "Нужна базовая карта мира"sv, // ru
        "Weltkarte erforderlich"sv, // de
        "É necessário o mapa mundial"sv, // pt
        "Serve la carta base mondiale"sv, // it
        "Wereldkaart vereist"sv, // nl
        "Verdenskart kreves"sv, // nb
        "Världskarta krävs"sv, // sv
        "Maailmankartta tarvitaan"sv, // fi
        "世界基本図が必要です"sv, // ja
        "세계 기본 지도가 필요합니다"sv, // ko
        "Wymagana mapa świata"sv, // pl
        "Потрібна базова карта світу"sv, // uk
        "Dünya haritası gerekli"sv, // tr
        "خريطة العالم الأساسية مطلوبة"sv, // ar
        "Απαιτείται παγκόσμιος χάρτης"sv, // el
        "需要世界底图"sv, // zh
        "نقشه پایه جهان لازم است"sv, // fa
        "Потребна је карта света"sv, // sr
        "Je nutná mapa světa"sv, // cs
        "Este necesară harta lumii"sv, // ro
        "Világtérkép szükséges"sv, // hu
    },
    {
        "World overview"sv, // en
        "Vista mundial"sv, // es
        "Vue mondiale"sv, // fr
        "Обзор мира"sv, // ru
        "Weltübersicht"sv, // de
        "Vista mundial"sv, // pt
        "Vista globale"sv, // it
        "Wereldoverzicht"sv, // nl
        "Verdensoversikt"sv, // nb
        "Världsöversikt"sv, // sv
        "Maailmankartta"sv, // fi
        "世界全図"sv, // ja
        "세계 개요"sv, // ko
        "Widok świata"sv, // pl
        "Огляд світу"sv, // uk
        "Dünya görünümü"sv, // tr
        "نظرة عالمية"sv, // ar
        "Παγκόσμια προβολή"sv, // el
        "世界概览"sv, // zh
        "نمای جهان"sv, // fa
        "Преглед света"sv, // sr
        "Přehled světa"sv, // cs
        "Vedere globală"sv, // ro
        "Világnézet"sv, // hu
    },
    {
        "Worldwide draft relief"sv, // en
        "Relieve mundial preliminar"sv, // es
        "Relief mondial provisoire"sv, // fr
        "Черновой рельеф мира"sv, // ru
        "Weltweites Grobrelief"sv, // de
        "Relevo mundial preliminar"sv, // pt
        "Rilievo mondiale preliminare"sv, // it
        "Grof wereldreliëf"sv, // nl
        "Grovt verdensrelieff"sv, // nb
        "Grov världsrelief"sv, // sv
        "Maailman karkea maasto"sv, // fi
        "世界概略地形"sv, // ja
        "세계 개략 지형"sv, // ko
        "Zgrubna rzeźba świata"sv, // pl
        "Чорновий рельєф світу"sv, // uk
        "Dünya arazi taslağı"sv, // tr
        "تضاريس عالمية أولية"sv, // ar
        "Πρόχειρο παγκόσμιο ανάγλυφο"sv, // el
        "全球粗略地形"sv, // zh
        "ناهمواری تقریبی جهان"sv, // fa
        "Нацрт рељефа света"sv, // sr
        "Hrubý reliéf světa"sv, // cs
        "Relief mondial preliminar"sv, // ro
        "Vázlatos világdomborzat"sv, // hu
    },
    {
        "Your cart"sv, // en
        "Tu cesta"sv, // es
        "Votre panier"sv, // fr
        "Ваша корзина"sv, // ru
        "Deine Auswahl"sv, // de
        "Seu carrinho"sv, // pt
        "Il tuo carrello"sv, // it
        "Uw winkelwagen"sv, // nl
        "Din handlekurv"sv, // nb
        "Din varukorg"sv, // sv
        "Ostoskorisi"sv, // fi
        "カート"sv, // ja
        "장바구니"sv, // ko
        "Twój koszyk"sv, // pl
        "Ваш кошик"sv, // uk
        "Sepetiniz"sv, // tr
        "سلتك"sv, // ar
        "Το καλάθι σας"sv, // el
        "购物车"sv, // zh
        "سبد شما"sv, // fa
        "Ваша корпа"sv, // sr
        "Váš košík"sv, // cs
        "Coșul dvs."sv, // ro
        "Az Ön kosara"sv, // hu
    },
    {
        "fathoms"sv, // en
        "brazas"sv, // es
        "brasses"sv, // fr
        "сажени"sv, // ru
        "Faden"sv, // de
        "braças"sv, // pt
        "braccia"sv, // it
        "vadems"sv, // nl
        "favner"sv, // nb
        "famnar"sv, // sv
        "syltä"sv, // fi
        "ファゾム"sv, // ja
        "패덤"sv, // ko
        "sążnie"sv, // pl
        "сажні"sv, // uk
        "kulaç"sv, // tr
        "قامات"sv, // ar
        "οργιές"sv, // el
        "英寻"sv, // zh
        "فاتوم"sv, // fa
        "хвати"sv, // sr
        "sáhy"sv, // cs
        "brațe"sv, // ro
        "öl"sv, // hu
    },
    {
        "latitude"sv, // en
        "latitud"sv, // es
        "latitude"sv, // fr
        "широта"sv, // ru
        "Breitengrad"sv, // de
        "latitude"sv, // pt
        "latitudine"sv, // it
        "breedtegraad"sv, // nl
        "breddegrad"sv, // nb
        "latitud"sv, // sv
        "leveysaste"sv, // fi
        "緯度"sv, // ja
        "위도"sv, // ko
        "szerokość"sv, // pl
        "широта"sv, // uk
        "enlem"sv, // tr
        "خط العرض"sv, // ar
        "πλάτος"sv, // el
        "纬度"sv, // zh
        "عرض جغرافیایی"sv, // fa
        "ширина"sv, // sr
        "šířka"sv, // cs
        "latitudine"sv, // ro
        "szélesség"sv, // hu
    },
    {
        "longitude"sv, // en
        "longitud"sv, // es
        "longitude"sv, // fr
        "долгота"sv, // ru
        "Längengrad"sv, // de
        "longitude"sv, // pt
        "longitudine"sv, // it
        "lengtegraad"sv, // nl
        "lengdegrad"sv, // nb
        "longitud"sv, // sv
        "pituusaste"sv, // fi
        "経度"sv, // ja
        "경도"sv, // ko
        "długość"sv, // pl
        "довгота"sv, // uk
        "boylam"sv, // tr
        "خط الطول"sv, // ar
        "μήκος"sv, // el
        "经度"sv, // zh
        "طول جغرافیایی"sv, // fa
        "дужина"sv, // sr
        "délka"sv, // cs
        "longitudine"sv, // ro
        "hosszúság"sv, // hu
    },
    {
        "tides"sv, // en
        "mareas"sv, // es
        "marées"sv, // fr
        "приливы"sv, // ru
        "Gezeiten"sv, // de
        "marés"sv, // pt
        "maree"sv, // it
        "getijden"sv, // nl
        "tidevann"sv, // nb
        "tidvatten"sv, // sv
        "vuorovedet"sv, // fi
        "潮汐"sv, // ja
        "조석"sv, // ko
        "pływy"sv, // pl
        "припливи"sv, // uk
        "gelgitler"sv, // tr
        "المد والجزر"sv, // ar
        "παλίρροιες"sv, // el
        "潮汐"sv, // zh
        "جزر و مد"sv, // fa
        "плима и осека"sv, // sr
        "příliv"sv, // cs
        "maree"sv, // ro
        "árapály"sv, // hu
    },
    {
        "unknown"sv, // en
        "desconocido"sv, // es
        "inconnu"sv, // fr
        "неизвестно"sv, // ru
        "unbekannt"sv, // de
        "desconhecido"sv, // pt
        "sconosciuto"sv, // it
        "onbekend"sv, // nl
        "ukjent"sv, // nb
        "okänd"sv, // sv
        "tuntematon"sv, // fi
        "不明"sv, // ja
        "미상"sv, // ko
        "nieznane"sv, // pl
        "невідомо"sv, // uk
        "bilinmiyor"sv, // tr
        "مجهول"sv, // ar
        "άγνωστο"sv, // el
        "未知"sv, // zh
        "نامشخص"sv, // fa
        "непознато"sv, // sr
        "neznámé"sv, // cs
        "necunoscut"sv, // ro
        "ismeretlen"sv, // hu
    },
    {
        "{} active   ·   {} queued   ·   {}/s"sv, // en
        "{} activas   ·   {} en cola   ·   {}/s"sv, // es
        "{} en cours   ·   {} en attente   ·   {}/s"sv, // fr
        "Активны {}   ·   В очереди {}   ·   {}/с"sv, // ru
        "{} aktiv   ·   {} wartend   ·   {}/s"sv, // de
        "{} ativos   ·   {} na fila   ·   {}/s"sv, // pt
        "{} in corso   ·   {} in attesa   ·   {}/s"sv, // it
        "{} actief   ·   {} in wachtrij   ·   {}/s"sv, // nl
        "{} aktive   ·   {} i kø   ·   {}/s"sv, // nb
        "{} aktiva   ·   {} i kö   ·   {}/s"sv, // sv
        "{} käynnissä   ·   {} jonossa   ·   {}/s"sv, // fi
        "実行中 {}   ·   待機中 {}   ·   {}/秒"sv, // ja
        "진행 중 {}   ·   대기 중 {}   ·   {}/초"sv, // ko
        "Aktywne {}   ·   W kolejce {}   ·   {}/s"sv, // pl
        "Активні {}   ·   У черзі {}   ·   {}/с"sv, // uk
        "{} etkin   ·   {} sırada   ·   {}/sn"sv, // tr
        "قيد التنفيذ {}   ·   بالانتظار {}   ·   {}/ث"sv, // ar
        "Ενεργά {}   ·   Σε αναμονή {}   ·   {}/δευτ."sv, // el
        "进行中 {}   ·   排队中 {}   ·   {}/秒"sv, // zh
        "فعال {}   ·   در صف {}   ·   {}/ث"sv, // fa
        "Активно {}   ·   На чекању {}   ·   {}/с"sv, // sr
        "Aktivní {}   ·   Ve frontě {}   ·   {}/s"sv, // cs
        "{} active   ·   {} în așteptare   ·   {}/s"sv, // ro
        "{} aktív   ·   {} várakozik   ·   {}/mp"sv, // hu
    },
    {
        "{} of 6"sv, // en
        "{} de 6"sv, // es
        "{} sur 6"sv, // fr
        "{} из 6"sv, // ru
        "{} von 6"sv, // de
        "{} de 6"sv, // pt
        "{} di 6"sv, // it
        "{} van 6"sv, // nl
        "{} av 6"sv, // nb
        "{} av 6"sv, // sv
        "{} / 6"sv, // fi
        "{} / 6"sv, // ja
        "{} / 6"sv, // ko
        "{} z 6"sv, // pl
        "{} з 6"sv, // uk
        "{} / 6"sv, // tr
        "{} من 6"sv, // ar
        "{} από 6"sv, // el
        "{} / 6"sv, // zh
        "{} از 6"sv, // fa
        "{} од 6"sv, // sr
        "{} z 6"sv, // cs
        "{} din 6"sv, // ro
        "{} / 6"sv, // hu
    },
    {
        "{} of {} installed"sv, // en
        "Instalados {} de {}"sv, // es
        "{} sur {} installés"sv, // fr
        "Установлено {} из {}"sv, // ru
        "{} von {} installiert"sv, // de
        "{} de {} instalados"sv, // pt
        "Installati {} di {}"sv, // it
        "{} van {} geïnstalleerd"sv, // nl
        "{} av {} installert"sv, // nb
        "{} av {} installerade"sv, // sv
        "Asennettu {} / {}"sv, // fi
        "インストール済み {} / {}"sv, // ja
        "설치 완료 {} / {}"sv, // ko
        "Zainstalowano {} z {}"sv, // pl
        "Встановлено {} з {}"sv, // uk
        "Kurulan {} / {}"sv, // tr
        "تم تثبيت {} من {}"sv, // ar
        "Εγκαταστάθηκαν {} από {}"sv, // el
        "已安装 {} / {}"sv, // zh
        "{} از {} نصب شد"sv, // fa
        "Инсталирано {} од {}"sv, // sr
        "Nainstalováno {} z {}"sv, // cs
        "Instalate {} din {}"sv, // ro
        "Telepítve {} / {}"sv, // hu
    },
    {
        "✓   NOAA terms accepted"sv, // en
        "✓   Condiciones de NOAA aceptadas"sv, // es
        "✓   Conditions NOAA acceptées"sv, // fr
        "✓   Условия NOAA приняты"sv, // ru
        "✓   NOAA-Bedingungen akzeptiert"sv, // de
        "✓   Termos da NOAA aceitos"sv, // pt
        "✓   Condizioni NOAA accettate"sv, // it
        "✓   NOAA-voorwaarden aanvaard"sv, // nl
        "✓   NOAA-vilkår godtatt"sv, // nb
        "✓   NOAA:s villkor godkända"sv, // sv
        "✓   NOAA:n ehdot hyväksytty"sv, // fi
        "✓   NOAAの規約に同意済み"sv, // ja
        "✓   NOAA 약관 동의 완료"sv, // ko
        "✓   Zaakceptowano warunki NOAA"sv, // pl
        "✓   Умови NOAA прийнято"sv, // uk
        "✓   NOAA koşulları kabul edildi"sv, // tr
        "✓   تم قبول شروط NOAA"sv, // ar
        "✓   Αποδοχή όρων NOAA"sv, // el
        "✓   已接受 NOAA 条款"sv, // zh
        "✓   شرایط NOAA پذیرفته شد"sv, // fa
        "✓   Услови NOAA су прихваћени"sv, // sr
        "✓   Podmínky NOAA přijaty"sv, // cs
        "✓   Condițiile NOAA acceptate"sv, // ro
        "✓   NOAA feltételek elfogadva"sv, // hu
    },
};
